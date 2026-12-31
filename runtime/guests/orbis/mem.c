/**
 * @file mem.c
 * @brief The guest address space of a loaded program and its allocator.
 *
 * One rl_vm of 2^bits bytes (at least 2^34) at the console's 16 KiB page.
 * Below 1 GiB sit the program's segments (relift-orbis loads at 0x400000),
 * [1 GiB, 1.25 GiB) is the kernel zone (thread blocks, argument blocks),
 * [4 GiB, 7/8 of the space) is the zone sceKernelMmap, thread stacks and
 * file mappings come from, and the last eighth holds addresses with no
 * memory behind them: the import stubs and the thread return stub.
 * A block's rl_vm tag says what it is (RL_ORBIS_TAG_*): a tag of zero is
 * free space, so the allocator needs no table of its own.
 */
#include "orbis_int.h"
#include "pm4_shadow.h"
#include "fast_writer.h"
#include "pm4_pair.h"
#include "fragment_cache.h"
#include "unchanged.h"
#include "pixel_vm.h"
#include "ps_refill_colors.h"
#include "ps_draw_owner.h"
#include "ps_external.h"
#include "videoout_ranges.h"
#include "fragment_projection.h"
#include "vkdev.h"
#include "capture.h"
#include "snapshot.h"
#include <relift/settings.h>
#include "fault_exit.h"
#include <relift/finish.h>

#include <inttypes.h>
#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
#include <immintrin.h>
#endif
#if defined(__linux__)
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rl_guest_desc g_guest = {
    .name = "orbis",
    .page_size = RL_ORBIS_PAGE,
    .address_bits = 40,
    .tick_hz = 1000000000,
};

static rl_vm g_vm;
static unsigned g_bits;
static unsigned g_want_bits = 40;
static bool g_ready;
static uint64_t g_mmap_lo, g_mmap_hi, g_stub_base;
static bool g_ps5_space;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
#ifdef RL_ORBIS_RDNA_DEBUG
#include "rdna_memory_debug.h"
#endif
static void (*g_stop_hook)(const char *kind, const char *text);
static uint64_t g_flex_id;

typedef struct flex_name {
    struct flex_name *next;
    uint64_t start, end, tag;
    char text[RL_ORBIS_FLEX_NAME_SIZE];
} flex_name;

static flex_name *g_flex_names;

typedef struct direct_span {
    struct direct_span *child[2];
    uint64_t start, end;
    int height;
} direct_span;

static direct_span *physical_spans, *virtual_spans;

static int span_height(const direct_span *s) { return s ? s->height : 0; }

static void span_refresh(direct_span *s)
{
    int l = span_height(s->child[0]), r = span_height(s->child[1]);
    s->height = 1 + (l > r ? l : r);
}

static direct_span *span_promote(direct_span *s, unsigned side)
{
    direct_span *top = s->child[side];
    s->child[side] = top->child[!side];
    top->child[!side] = s;
    span_refresh(s);
    span_refresh(top);
    return top;
}

static direct_span *span_balance(direct_span *s)
{
    span_refresh(s);
    int skew = span_height(s->child[1]) - span_height(s->child[0]);
    if (skew >= -1 && skew <= 1)
        return s;
    unsigned side = skew > 0;
    direct_span *heavy = s->child[side];
    if (span_height(heavy->child[!side]) > span_height(heavy->child[side]))
        s->child[side] = span_promote(heavy, !side);
    return span_promote(s, side);
}

static direct_span *span_insert(direct_span *root, direct_span *s, uint64_t start, uint64_t size)
{
    if (!root) {
        *s = (direct_span){ .start = start, .end = start + size, .height = 1 };
        return s;
    }
    unsigned side = start > root->start;
    root->child[side] = span_insert(root->child[side], s, start, size);
    return span_balance(root);
}

static direct_span *span_remove(direct_span *root, uint64_t start)
{
    if (root->start == start) {
        if (!root->child[0] || !root->child[1])
            return root->child[0] ? root->child[0] : root->child[1];
        direct_span *next = root->child[1];
        while (next->child[0])
            next = next->child[0];
        next->child[1] = span_remove(root->child[1], next->start);
        next->child[0] = root->child[0];
        return span_balance(next);
    }
    unsigned side = start > root->start;
    root->child[side] = span_remove(root->child[side], start);
    return span_balance(root);
}

static direct_span *span_overlap(direct_span *s, uint64_t start, uint64_t size)
{
    while (s) {
        if (start >= s->end)
            s = s->child[1];
        else if (start < s->start && size <= s->start - start)
            s = s->child[0];
        else
            return s;
    }
    return NULL;
}

typedef struct direct_alloc direct_alloc;
typedef struct direct_view {
    direct_span span;
    struct direct_view *next, **link;
    direct_alloc *alloc;
    uint64_t addr, size;
    uint64_t offset;
    bool gpu_only;
} direct_view;

struct direct_alloc {
    direct_span span;
    direct_alloc *next;
    size_t live_views;
    uint64_t offset, size, lifetime;
    uint32_t type;
    uint8_t *page_types;
    bool amm_owned;
#if defined(__linux__)
    uint64_t backing_offset, backing_size;
    uint8_t *delta_view;
    bool mapped;
#else
    rl_shm backing;
#endif
};

typedef struct direct_pin {
    uint64_t token, addr, size, physical;
} direct_pin;

static direct_pin g_pin;
static uint64_t g_pin_serial;
static size_t g_pin_waiters;
static pthread_cond_t g_pin_changed = PTHREAD_COND_INITIALIZER;

static rl_fragment_vm_cache *g_fragment;
static uint64_t g_fragment_serial, g_fragment_generation;
#ifdef RL_ORBIS_COPY_READS
static uint64_t g_fragment_read;
#endif
static bool g_versions, g_cpu_rollback_failed;
#if defined(__linux__)
static bool g_delta_unmap_failed;
#endif
static uint64_t g_versions_map;
static uint64_t g_pixel_topology;

#ifdef RL_ORBIS_TEST_LIVE_OWNER
static uint64_t external_reads, external_writes, external_registrations, external_modes;

static void external_event(uint64_t *serial)
{
    if (*serial != UINT64_MAX)
        ++*serial;
}
#endif

static void fragment_drop_locked(void)
{
    g_fragment_generation = 0;
    free(g_fragment);
    g_fragment = NULL;
}

static void topology_locked(rl_shadow_kind kind)
{
    if (g_versions)
        rl_versions_reset_locked();
    if (g_pixel_topology != UINT64_MAX)
        ++g_pixel_topology;
    if (g_fragment)
        fragment_drop_locked();
    rl_shadow_stop(kind);
}

#ifdef RL_ORBIS_COPY_READS
static void fragment_touch_locked(uint64_t addr, size_t bytes, bool write);
#endif

static void fragment_write_locked(uint64_t addr, size_t bytes)
{
    if (atomic_load(&rl_fast_writer_active))
        rl_fast_writer_overwrite(addr, bytes);
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    external_event(&external_writes);
#endif
    if (g_versions)
        rl_versions_write_locked(addr, bytes);
#ifdef RL_ORBIS_COPY_READS
    fragment_touch_locked(addr, bytes, true);
}

static void fragment_touch_locked(uint64_t addr, size_t bytes, bool write)
{
#endif
    if (!g_fragment_generation || !bytes)
        return;
    const rl_fragment_projection *p = &g_fragment->value;
    for (unsigned k = 0; k < 2; ++k) {
        const rl_orbis_direct_run *runs = p->inverse[k];
        size_t lo = 0, hi = p->count[k];
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (runs[mid].addr + runs[mid].size <= addr)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (bytes > UINT64_MAX - addr || (lo < p->count[k] && runs[lo].addr < addr + bytes)) {
#ifdef RL_ORBIS_COPY_READS
            if (!write) {
                g_fragment_read = g_fragment_generation;
                return;
            }
#endif
            g_fragment_generation = 0;
            return;
        }
    }
}

/** Pending references are one-based indices into immutable registrations of the
 * same generation. A close cancels both atomically. Only the clock's copy can
 * outlive the port; it must not alias a reused ring slot on reopen. */
static struct {
    uint64_t generation;
    rl_video_range registered[RL_VIDEO_BUFFERS];
    unsigned pending[RL_VIDEO_FLIPS];
} video;
static struct {
    uint64_t generation;
    unsigned slot;
    rl_video_range range;
} scanout;

bool rl_orbis_video_register(uint64_t generation, unsigned first, unsigned count, const rl_video_range *ranges)
{
    if (!generation || !ranges || !count || first >= RL_VIDEO_BUFFERS || count > RL_VIDEO_BUFFERS - first)
        return false;
    pthread_mutex_lock(&g_lock);
    bool ok = !video.generation || video.generation == generation;
    for (unsigned i = 0; ok && i < count; ++i) {
        uint64_t addr = ranges[i].addr;
        ok = !video.registered[first + i].bytes && addr && ranges[i].bytes &&
             addr < g_vm.size && ranges[i].bytes <= g_vm.size - addr;
    }
    if (ok) {
#ifdef RL_ORBIS_TEST_LIVE_OWNER
        external_event(&external_registrations);
#endif
        video.generation = generation;
        for (unsigned i = 0; i < count; ++i) {
            fragment_write_locked(ranges[i].addr, ranges[i].bytes);
            video.registered[first + i] = ranges[i];
        }
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

bool rl_orbis_video_enqueue(uint64_t generation, unsigned slot, unsigned index)
{
    pthread_mutex_lock(&g_lock);
    bool ok = generation && generation == video.generation && slot < RL_VIDEO_FLIPS &&
              !video.pending[slot] && index < RL_VIDEO_BUFFERS && video.registered[index].bytes;
    if (ok)
        video.pending[slot] = index + 1;
    pthread_mutex_unlock(&g_lock);
    return ok;
}

bool rl_orbis_video_begin(uint64_t generation, unsigned slot, unsigned index)
{
    pthread_mutex_lock(&g_lock);
    bool ok = !scanout.generation && generation && generation == video.generation && slot < RL_VIDEO_FLIPS &&
              index < RL_VIDEO_BUFFERS && video.pending[slot] == index + 1;
    if (ok) {
        scanout.generation = generation;
        scanout.slot = slot;
        scanout.range = video.registered[index];
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

bool rl_orbis_video_end(uint64_t generation, unsigned slot)
{
    pthread_mutex_lock(&g_lock);
    bool ok = generation && generation == scanout.generation && slot == scanout.slot;
    if (ok) {
        if (generation == video.generation)
            video.pending[slot] = 0;
        memset(&scanout, 0, sizeof scanout);
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

bool rl_orbis_video_cancel(uint64_t generation)
{
    pthread_mutex_lock(&g_lock);
    bool ok = !video.generation || generation == video.generation;
    if (ok)
        memset(&video, 0, sizeof video);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

static bool video_overlap(rl_video_range r, uint64_t start, uint64_t end)
{
    return r.bytes && start < r.addr + r.bytes && r.addr < end;
}

bool rl_orbis_video_observed_locked(uint64_t addr, uint64_t bytes)
{
    if (!addr || !bytes || addr >= g_vm.size || bytes > g_vm.size - addr)
        return true;
    if (video_overlap(scanout.range, addr, addr + bytes))
        return true;
    if (video.generation) {
        for (unsigned i = 0; i < RL_VIDEO_BUFFERS; ++i)
            if (video_overlap(video.registered[i], addr, addr + bytes))
                return true;
    }
    return false;
}

static void write_backstop_locked(uint64_t addr, size_t bytes)
{
    fragment_write_locked(addr, bytes);
    rl_shadow_access(SH_BACKSTOP, addr, bytes, true);
}

static bool pin_overlaps(uint64_t start, uint64_t at, uint64_t size)
{
    return g_pin.token && size && (at < start ? start - at < size : at - start < g_pin.size);
}

#if !defined(__ANDROID__)
static void cancel_pin_wait(void *unused)
{
    (void)unused;
    --g_pin_waiters;
    pthread_mutex_unlock(&g_lock);
}
#endif

static void wait_for_pin(void)
{
    if (!g_pin.token)
        return;
    ++g_pin_waiters;
#if !defined(__ANDROID__)
    pthread_cleanup_push(cancel_pin_wait, NULL);
#endif
    while (g_pin.token)
        pthread_cond_wait(&g_pin_changed, &g_lock);
#if !defined(__ANDROID__)
    pthread_cleanup_pop(0);
#endif
    --g_pin_waiters;
}

static void wait_for_address(uint64_t addr, uint64_t size)
{
    topology_locked(SH_MAP);
    if (pin_overlaps(g_pin.addr, addr, size))
        wait_for_pin();
}

static direct_alloc *g_direct_allocs;
static direct_alloc **g_direct_prefix = &g_direct_allocs;
static uint64_t g_direct_prefix_end;
#if defined(__linux__)
static rl_shm g_direct_backing = { .fd = -1 };
#endif
static uint64_t g_direct_limit, g_flex_limit;
static direct_view *g_direct_views;
typedef struct image_gpu_range {
    struct image_gpu_range *next;
    uint64_t start, end;
} image_gpu_range;
static image_gpu_range *g_image_gpu[2];
static bool g_image_gpu_assumed;
static const rl_orbis_segment *g_image_headers;
static size_t g_image_header_count;
static const uint32_t g_image_gpu_bits[] = { RL_ORBIS_PROT_GPU_READ, RL_ORBIS_PROT_GPU_WRITE };
enum { DIRECT_TAG = 8, RESERVATION_TAG = 9 };
static uint64_t g_reservation_id, g_direct_view_id, g_direct_lifetime;
#define FLEX_PROT_SHIFT 56
#define GPU_ONLY_VIEW (UINT64_C(1) << 55)

enum { KERNEL_LO = 0x40000000ull, KERNEL_HI = 0x50000000ull, MMAP_LO = 0x100000000ull };
enum { FLEX_TAG = 7, FLEX_TAG_SHIFT = 8, FLEX_TAG_MASK = (1 << FLEX_TAG_SHIFT) - 1 };

void rl_orbis_set_bits(unsigned bits) { g_want_bits = bits; }

void rl_orbis_set_stop_hook(void (*hook)(const char *kind, const char *text)) { g_stop_hook = hook; }

_Noreturn void rl_orbis_stop_private(const char *kind, const char *summary, const char *detail)
{
    if (g_stop_hook)
        g_stop_hook(kind, summary);
    rl_stop_local(kind, summary, detail);
}

_Noreturn void rl_orbis_stop(const char *kind, const char *fmt, ...)
{
    char text[900];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (g_stop_hook)
        g_stop_hook(kind, text);
    rl_stop(kind, "%s", text);
}

static size_t stop_arg_bytes(uint64_t addr, uint8_t out[64])
{
    if (!addr)
        return 0;
    size_t n = 64;
    if (!rl_orbis_guest_accessible(addr, n, RL_VM_R)) {
        n = 0;
        while (n < 64 && rl_orbis_guest_accessible(addr, n + 1, RL_VM_R))
            n++;
    }
    return n && rl_orbis_read(addr, out, n) ? n : 0;
}

_Noreturn void rl_orbis_stop_import_args_detail(const uint64_t args[6], const char *kind, const char *name,
                                                 const char *reason, const char *context)
{
    char summary[192];
    snprintf(summary, sizeof summary, "%s: %s", name, reason);
    static const char *const regs[] = { "rdi", "rsi", "rdx", "rcx", "r8", "r9" };
    static const char hex[] = "0123456789abcdef";
    char detail[1600];
    size_t used = 0;
    if (context) {
        int n = snprintf(detail, sizeof detail, "%s\n", context);
        if (n > 0 && (size_t)n < sizeof detail)
            used = (size_t)n;
    }
    for (size_t i = 0; i < sizeof regs / sizeof regs[0]; i++) {
        uint8_t bytes[64];
        size_t n = stop_arg_bytes(args[i], bytes);
        char payload[129];
        for (size_t j = 0; j < n; j++) {
            payload[j * 2] = hex[bytes[j] >> 4];
            payload[j * 2 + 1] = hex[bytes[j] & 15];
        }
        payload[2 * n] = 0;
        int written = snprintf(detail + used, sizeof detail - used, "argument %s=0x%016" PRIx64 " %s%s\n",
                               regs[i], args[i], n ? "bytes=" : args[i] ? "unreadable" : "null", payload);
        if (written < 0 || (size_t)written >= sizeof detail - used)
            break;
        used += (size_t)written;
    }
    detail[used] = 0;
    rl_orbis_stop_private(kind, summary, detail);
}

_Noreturn void rl_orbis_stop_import_args(const uint64_t args[6], const char *kind, const char *name, const char *reason)
{
    rl_orbis_stop_import_args_detail(args, kind, name, reason, NULL);
}

rl_vm *rl_orbis_vm(void) { return &g_vm; }

static direct_view *direct_view_at(uint64_t addr)
{
    return (direct_view *)span_overlap(virtual_spans, addr, 1);
}

static bool gpu_direct_block(const rl_vm_block *b)
{
    return (b->tag & FLEX_TAG_MASK) == DIRECT_TAG && b->perm == RL_VM_NONE;
}

static const char *compute_view_region(uint64_t anchor, rl_vm_block *b)
{
    if (!b->tag || (!(b->perm & RL_VM_R) && !gpu_direct_block(b)) || !b->size || b->addr >= (UINT64_C(1) << 48)
        || b->size > (UINT64_C(1) << 48) - b->addr || b->size > SIZE_MAX)
        return "compute live view needs a mapped CPU-readable span";
    if ((b->tag & FLEX_TAG_MASK) != DIRECT_TAG)
        return NULL;
    const direct_view *v = direct_view_at(anchor);
    if (!v)
        return "compute live view has no direct mapping record";
    if (gpu_direct_block(b) && (!v->gpu_only || !((b->tag >> FLEX_PROT_SHIFT) & RL_ORBIS_PROT_GPU_READ)))
        return "compute live view needs GPU read permission";
    uint64_t end = b->addr + b->size;
    if (end > v->span.end)
        end = v->span.end;
    if (b->addr < v->addr)
        b->addr = v->addr;
    b->size = end - b->addr;
    return NULL;
}

const char *rl_orbis_compute_view_lock(uint64_t anchor, uint64_t *base, size_t *bytes)
{
    pthread_mutex_lock(&g_lock);
    rl_vm_block b = rl_vm_query(&g_vm, anchor);
    const char *reason = compute_view_region(anchor, &b);
    if (reason) {
        pthread_mutex_unlock(&g_lock);
        return reason;
    }
    *base = b.addr;
    *bytes = (size_t)b.size;
    return NULL;
}

const char *rl_orbis_compute_view_aliases_locked(uint64_t addr, size_t bytes)
{
    if (!bytes || bytes > UINT64_MAX - addr)
        return "compute live view invalid span";
    const uint64_t end = addr + bytes;
    for (const direct_view *v = g_direct_views; v; v = v->next) {
        if (v->alloc->live_views < 2 || v->addr >= end || v->addr + v->size <= addr)
            continue;
        uint64_t start = v->offset + (addr > v->addr ? addr - v->addr : 0);
        uint64_t stop = v->offset + (end < v->addr + v->size ? end - v->addr : v->size);
        for (const direct_view *x = g_direct_views; x; x = x->next) {
            if (x == v || x->alloc != v->alloc || x->offset >= stop || x->offset + x->size <= start)
                continue;
            uint64_t first = x->addr + (start > x->offset ? start - x->offset : 0);
            uint64_t last = x->addr + (stop < x->offset + x->size ? stop - x->offset : x->size);
            if (first < end && addr < last)
                return "compute live view has overlapping bound guest-VA aliases";
            for (uint64_t at = first; at < last;) {
                rl_vm_block b = rl_vm_query(&g_vm, at);
                if (!b.size || b.addr > at || b.addr + b.size <= at)
                    return "compute live view lost a direct alias";
                if (b.perm & RL_VM_X)
                    return "compute live view has an executable guest-VA alias";
                at = b.addr + b.size;
            }
            if (rl_cw_host_code_guarded(&g_vm, first, last - first))
                return "compute live view has a watched guest-VA alias";
        }
    }
    return NULL;
}

void rl_orbis_compute_view_unlock(void)
{
    pthread_mutex_unlock(&g_lock);
}
uint8_t *rl_orbis_mem(void) { return g_vm.base; }
unsigned rl_orbis_bits(void) { return g_bits; }
bool rl_orbis_ps5_space(void) { return g_ps5_space; }
uint64_t rl_orbis_stub_base(void) { return g_stub_base; }
uint64_t rl_orbis_mmap_lo(void) { return g_mmap_lo; }
uint64_t rl_orbis_mmap_hi(void) { return g_mmap_hi; }

static uint64_t page_up(uint64_t v) { return (v + RL_ORBIS_PAGE - 1) & ~(RL_ORBIS_PAGE - 1); }

/** Retail 13.60 protection query observations: https://github.com/boykopovar/AnyPS5/pull/6825 */
static uint32_t direct_protection(uint32_t prot)
{
    if (prot & RL_ORBIS_PROT_WRITE)
        prot |= RL_ORBIS_PROT_READ;
    if (prot & RL_ORBIS_AMPR_WRITE)
        prot |= RL_ORBIS_AMPR_READ;
    return prot;
}

static uint32_t perm_of(uint32_t prot)
{
    uint32_t p = RL_VM_NONE;
    if (prot & RL_ORBIS_PROT_READ)
        p |= RL_VM_R;
    if (prot & RL_ORBIS_PROT_WRITE)
        p |= RL_VM_RW;
    if (prot & RL_ORBIS_PROT_EXEC)
        p |= RL_VM_X | RL_VM_R;
    return p;
}

/** PS5 12.09 probes reserved 16 GiB at hints through 512 GiB and obtained nothing at or above 1 TiB:
 * https://github.com/mihawk-99/PS5_PayloadSDK/blob/88d6e41ec7ee7e76d871ff14cd78b5cc4c8e5989/platform/docs/PROBE.md#L92-L106
 * Fixed placement above the measured hints and below the Relift stub tail is a compatibility choice,
 * not a claim about the original kernel's exact allowable ranges. The tail holds only this run's
 * import stubs plus the two synthetic returns, rounded to a guest page.
 */
static bool amm_fault(const rl_fault *f)
{
    if (!f->guard_slot && g_vm.size == RL_AMM_END && f->guest_addr >= RL_AMM_START &&
        f->guest_addr < RL_AMM_END + RL_VM_GUARD_HI) {
        static const char message[] = "orbis-ampr: unmapped or protected AMM access\n";
        rl_signal_stop(message, sizeof message - 1);
    }
    return false;
}

static int init_space(const char *app0, bool direct, bool ps5, size_t imports)
{
    rl_orbis_time_reset();
    rl_orbis_json_reset();
    rl_orbis_mspace_reset();
    rl_orbis_share_reset();
    if (g_ready)
        return rl_orbis_fs_init(app0);
    const bool amm = ps5 && rl_orbis_local_control("sceAmprAmmGetVirtualAddressRanges");
    g_guest.address_bits = amm ? 44 : 40;
    if (rl_core_init(&g_guest, rl_x64_cpu()) != 0)
        return -1;
    unsigned bits = g_want_bits < 34 ? 34 : g_want_bits > 40 ? 40 : g_want_bits;
    if (amm) {
        if ((!direct || rl_vm_init_direct(&g_vm, RL_ORBIS_IMAGE_BASE, RL_AMM_END)) &&
            rl_vm_init_size(&g_vm, RL_AMM_END, 0))
            return -1;
        if (rl_vm_set(&g_vm, RL_AMM_START, RL_AMM_END - RL_AMM_START, RL_VM_NONE, RESERVATION_TAG, RL_VM_KEEP)) {
            rl_vm_destroy(&g_vm);
            return -1;
        }
    } else if (!direct || rl_vm_init_direct(&g_vm, RL_ORBIS_IMAGE_BASE, 1ull << bits) != 0) {
        if (direct)
            rl_log(RL_LOG_INFO, "orbis", "native-x64-address: exact guest space unavailable; using lifted code");
        for (; bits >= 34; bits -= 2)
            if (rl_vm_init(&g_vm, bits, 0) == 0)
                break;
    }
    if (bits < 34)
        return -1;
    g_bits = amm ? 44 : bits;
    uint64_t size = 1ull << bits;
    g_mmap_lo = MMAP_LO;
    g_mmap_hi = size / 8 * 7;
    if (ps5 && imports > (size - g_mmap_hi) / RL_ORBIS_STUB_SIZE - 2) {
        rl_vm_destroy(&g_vm);
        return -1;
    }
    g_stub_base = ps5 ? size - page_up((imports + 2) * RL_ORBIS_STUB_SIZE) : g_mmap_hi;
    g_ps5_space = ps5;
    rl_x64_set_address_bits(g_bits);
    rl_set_mem_base(g_vm.base);
    rl_fault_install(&g_vm);
    if (amm && (!rl_fault_installed() || !rl_fault_add_hook(amm_fault)))
        rl_orbis_stop("orbis-ampr", "sceAmprAmmGetVirtualAddressRanges: AMM fault guard unavailable");
    g_ready = true;
    return rl_orbis_fs_init(app0);
}

int rl_orbis_init(const char *app0) { return rl_orbis_init_space(app0, false); }
int rl_orbis_init_space(const char *app0, bool direct) { return init_space(app0, direct, false, 0); }
int rl_orbis_init_ps5_space(const char *app0, bool direct, size_t imports) { return init_space(app0, direct, true, imports); }

static int fixed_range_error(void)
{
    return g_ps5_space ? RL_ORBIS_FIXED_RANGE : RL_ORBIS_EINVAL;
}

static bool fixed_user_range(uint64_t addr, uint64_t size)
{
    return addr >= g_mmap_lo && addr < g_stub_base && size <= g_stub_base - addr;
}

static bool is_reservation(uint64_t tag) { return (tag & FLEX_TAG_MASK) == RESERVATION_TAG; }

static bool mapped_with_permissions(uint64_t addr, uint64_t n, bool cpu, uint32_t perm)
{
    bool allowed = true;
    if (n == 0)
        return true;
    if (addr + n < addr || addr + n > g_vm.size)
        return false;
    for (uint64_t p = addr; p < addr + n;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        if (b.tag == RL_ORBIS_TAG_KERNEL && b.perm == RL_VM_NONE)
            rl_orbis_check_defaults_guard(p);
        if (b.tag == 0 || is_reservation(b.tag) || (cpu && (b.tag & FLEX_TAG_MASK) == DIRECT_TAG && (b.tag & GPU_ONLY_VIEW)))
            return false;
        allowed &= (b.perm & perm) == perm;
        p = b.addr + b.size;
    }
    return allowed;
}

static bool mapped_range(uint64_t addr, uint64_t n, bool cpu) { return mapped_with_permissions(addr, n, cpu, 0); }

bool rl_orbis_guest_accessible(uint64_t addr, size_t n, uint32_t perm)
{
    return mapped_with_permissions(addr, n, false, perm);
}

bool rl_orbis_mapped(uint64_t addr, uint64_t n) { return mapped_range(addr, n, false); }

bool rl_orbis_read(uint64_t addr, void *dst, size_t n)
{
    if (!mapped_range(addr, n, true))
        return false;
    return rl_vm_kernel_read_checked(&g_vm, dst, addr, n) == 0;
}

bool rl_orbis_write(uint64_t addr, const void *src, size_t n)
{
    if (!mapped_range(addr, n, true))
        return false;
    if (atomic_load(&rl_fast_writer_active))
        rl_fast_writer_overwrite(addr, n);
    return rl_vm_kernel_write_checked(&g_vm, addr, src, n) == 0;
}

bool rl_orbis_read_cstr(uint64_t addr, char *dst, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (!rl_orbis_read(addr + i, dst + i, 1))
            return false;
        if (dst[i] == 0)
            return true;
    }
    return false;
}

uint64_t rl_orbis_ld64(uint64_t addr)
{
    uint64_t v = 0;
    return rl_orbis_read(addr, &v, 8) ? v : 0;
}

static bool range_free(uint64_t a, uint64_t len, uint64_t *next)
{
    for (uint64_t p = a; p < a + len;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        if (b.tag != 0) {
            *next = b.addr + b.size;
            return false;
        }
        p = b.addr + b.size;
    }
    return true;
}

static uint64_t find_gap(uint64_t lo, uint64_t hi, uint64_t len, uint64_t align)
{
    if (align < RL_ORBIS_PAGE)
        align = RL_ORBIS_PAGE;
    uint64_t a = lo;
    for (;;) {
        a = (a + align - 1) & ~(align - 1);
        if (a + len > hi || a + len < a)
            return 0;
        uint64_t next = 0;
        if (range_free(a, len, &next))
            return a;
        a = next;
    }
}

uint64_t rl_orbis_alloc(uint64_t len, uint64_t align, uint64_t lo, uint64_t hi, uint32_t tag, uint32_t prot)
{
    len = page_up(len);
    if (len == 0)
        return 0;
    pthread_mutex_lock(&g_lock);
    topology_locked(SH_MAP);
    uint64_t a = find_gap(lo, hi, len, align);
    if (a && rl_vm_set(&g_vm, a, len, perm_of(prot), tag, RL_VM_FRESH) != 0)
        a = 0;
    pthread_mutex_unlock(&g_lock);
    return a;
}

uint64_t rl_orbis_kernel_alloc(uint64_t len) { return rl_orbis_alloc(len, RL_ORBIS_PAGE, KERNEL_LO, KERNEL_HI, RL_ORBIS_TAG_KERNEL, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE); }

void rl_orbis_release(uint64_t addr, uint64_t len)
{
    pthread_mutex_lock(&g_lock);
    wait_for_address(addr, page_up(len));
    (void)rl_vm_set(&g_vm, addr, page_up(len), RL_VM_NONE, 0, RL_VM_DISCARD);
    pthread_mutex_unlock(&g_lock);
}

uint64_t rl_orbis_stack_alloc_guarded(uint64_t size, uint64_t guard)
{
    if (!size || size > UINT64_MAX - (RL_ORBIS_PAGE - 1) || guard > UINT64_MAX - (RL_ORBIS_PAGE - 1))
        return 0;
    size = page_up(size);
    guard = page_up(guard);
    if (size > UINT64_MAX - guard || size + guard > g_mmap_hi - g_mmap_lo)
        return 0;
    const uint64_t len = size + guard;
    uint64_t a = rl_orbis_alloc(len, RL_ORBIS_PAGE, g_mmap_lo, g_mmap_hi, RL_ORBIS_TAG_STACK, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE);
    if (!a || !guard)
        return a;
    pthread_mutex_lock(&g_lock);
    wait_for_address(a, guard);
    int rc = rl_vm_set(&g_vm, a, guard, RL_VM_NONE, RL_ORBIS_TAG_GUARD, RL_VM_KEEP);
    pthread_mutex_unlock(&g_lock);
    if (rc) {
        rl_orbis_release(a, len);
        return 0;
    }
    return a + guard;
}

void rl_orbis_stack_free_guarded(uint64_t base, uint64_t size, uint64_t guard)
{
    guard = page_up(guard);
    rl_orbis_release(base - guard, page_up(size) + guard);
}

uint64_t rl_orbis_stack_alloc(uint64_t size) { return rl_orbis_stack_alloc_guarded(size, RL_ORBIS_PAGE); }
void rl_orbis_stack_free(uint64_t base, uint64_t size) { rl_orbis_stack_free_guarded(base, size, RL_ORBIS_PAGE); }

int rl_orbis_map_fixed(uint64_t addr, uint64_t len, uint32_t prot)
{
    len = page_up(len);
    if (addr % RL_ORBIS_PAGE || len == 0 || addr + len < addr || addr + len > g_stub_base)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    wait_for_address(addr, len);
    uint64_t next = 0;
    int rc = 0;
    if (!range_free(addr, len, &next))
        rc = RL_ORBIS_EEXIST;
    else if (rl_vm_set(&g_vm, addr, len, perm_of(prot), RL_ORBIS_TAG_IMAGE, RL_VM_FRESH) != 0)
        rc = RL_ORBIS_ENOMEM;
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rl_orbis_protect(uint64_t addr, uint64_t len, uint32_t prot)
{
    len = page_up(len);
    if (addr % RL_ORBIS_PAGE)
        return RL_ORBIS_ENOMEM;
    pthread_mutex_lock(&g_lock);
    wait_for_address(addr, len);
    if (!mapped_range(addr, len, true)) {
        pthread_mutex_unlock(&g_lock);
        return RL_ORBIS_ENOMEM;
    }
    int rc = 0;
    for (uint64_t p = addr; p < addr + len && rc == 0;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        uint64_t end = b.addr + b.size < addr + len ? b.addr + b.size : addr + len;
        if (rl_vm_set(&g_vm, p, end - p, perm_of(prot), b.tag, RL_VM_KEEP) != 0)
            rc = RL_ORBIS_ENOMEM;
        p = end;
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

static bool empty_backing(uint64_t addr, uint64_t len, bool allow_free)
{
    for (uint64_t p = addr; p < addr + len;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        if (!is_reservation(b.tag) && (b.tag || !allow_free))
            return false;
        p = b.addr + b.size;
    }
    return true;
}

static bool is_flex(uint64_t tag) { return (tag & FLEX_TAG_MASK) == FLEX_TAG; }

enum { ORBIS_MAP_EXCL = 0x4000, ORBIS_MS_ASYNC = 1, ORBIS_MS_INVALIDATE = 2 };

#define FLEX_PROT_MASK (UINT64_C(0xff) << FLEX_PROT_SHIFT)

/** @brief The image-only RW window preserves v1 compatibility, not a native
 * GPU permission claim: there is no native evidence for ELF image rights.
 * Never extend this exception beyond the original block. For device mappings
 * GPU read is mandatory. GPU-only direct views publish through their allocation.
 */
const char *rl_orbis_compute_page_run_locked(const rl_vm_block *first, uint64_t page, uint64_t *run_end,
                                             uint32_t *writable)
{
    rl_vm_block b = rl_vm_query(&g_vm, page);
    const char *reason = compute_view_region(page, &b);
    if (reason)
        return reason;
    const uint64_t end = b.addr + b.size;
    if (page < b.addr || page >= end || end - page < RL_ORBIS_PAGE)
        return "compute live view requires whole mapped pages";
    if ((first->tag == RL_ORBIS_TAG_IMAGE) != (b.tag == RL_ORBIS_TAG_IMAGE))
        return "compute live view cannot mix image and device mappings";
    if (b.tag == RL_ORBIS_TAG_IMAGE) {
        if (b.addr != first->addr || !(b.perm & RL_VM_W))
            return "compute live view needs one writable image block";
        *writable = 1;
    } else {
        uint32_t prot = 0;
        if (is_flex(b.tag) || (b.tag & FLEX_TAG_MASK) == DIRECT_TAG)
            prot = (uint32_t)(b.tag >> FLEX_PROT_SHIFT);
        if (!(prot & RL_ORBIS_PROT_GPU_READ))
            return "compute live view needs GPU read permission";
        *writable = ((b.perm & RL_VM_W) || gpu_direct_block(&b)) && (prot & RL_ORBIS_PROT_GPU_WRITE);
    }
    *run_end = end - (end - page) % RL_ORBIS_PAGE;
    return NULL;
}

const char *rl_orbis_compute_page(uint64_t anchor, uint64_t page, uint32_t *writable)
{
    const rl_vm_block first = rl_vm_query(&g_vm, anchor);
    uint64_t run_end;
    return rl_orbis_compute_page_run_locked(&first, page, &run_end, writable);
}

static uint64_t flex_tag(uint64_t tag, uint32_t prot)
{
    return (tag & ~FLEX_PROT_MASK) | ((uint64_t)prot << FLEX_PROT_SHIFT);
}

bool rl_orbis_guest_private(uint64_t addr, size_t n)
{
    if (n > UINT64_MAX - addr)
        return false;
    const uint64_t end = addr + n;
    for (uint64_t at = addr; at < end;) {
        rl_vm_block b = rl_vm_query(&g_vm, at);
        if (b.tag != RL_ORBIS_TAG_MMAP && b.tag != RL_ORBIS_TAG_STACK &&
            b.tag != RL_ORBIS_TAG_KERNEL && b.tag != RL_ORBIS_TAG_IMAGE && !is_flex(b.tag))
            return false;
        at = b.addr + b.size;
    }
    return true;
}

/** @brief Whether [addr, addr + len) holds only memory mmap may replace (nothing, or mappings it made). */
static bool replaceable(uint64_t addr, uint64_t len, bool unmap)
{
    for (uint64_t p = addr; p < addr + len;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        if (b.tag != 0 && b.tag != RL_ORBIS_TAG_MMAP && b.tag != RL_ORBIS_TAG_FILE && !(unmap && is_flex(b.tag)))
            return false;
        p = b.addr + b.size;
    }
    return true;
}

int rl_orbis_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, int64_t off, uint64_t *out)
{
    enum { KNOWN_PROT = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_EXEC | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE };
    if (len == 0 || (prot & ~KNOWN_PROT))
        return RL_ORBIS_EINVAL;
    bool anon = flags & RL_ORBIS_MAP_ANON;
    bool shared = flags & RL_ORBIS_MAP_SHARED, priv = flags & RL_ORBIS_MAP_PRIVATE;
    if (shared == priv && !anon)
        return RL_ORBIS_EINVAL;
    if (anon ? fd != -1 : (fd < 0 || off < 0 || (uint64_t)off % RL_ORBIS_PAGE))
        return RL_ORBIS_EINVAL;
    if (!anon && shared && (prot & RL_ORBIS_PROT_WRITE))
        return RL_ORBIS_ENODEV;
    uint64_t size = page_up(len);
    if (size < len)
        return RL_ORBIS_ENOMEM;
    unsigned shift = ((unsigned)flags >> RL_ORBIS_MAP_ALIGN_SHIFT) & 0x3f;
    uint64_t align = shift >= 14 && shift < 40 ? 1ull << shift : RL_ORBIS_PAGE;
    uint32_t tag = anon ? RL_ORBIS_TAG_MMAP : RL_ORBIS_TAG_FILE;
    pthread_mutex_lock(&g_lock);
    if (flags & RL_ORBIS_MAP_FIXED)
        wait_for_address(addr, size);
    else
        topology_locked(SH_MAP);
    uint64_t a = 0;
    int rc = 0;
    if (flags & RL_ORBIS_MAP_FIXED) {
        uint64_t next = 0;
        if (addr % RL_ORBIS_PAGE || !fixed_user_range(addr, size))
            rc = RL_ORBIS_EINVAL;
        else if ((flags & ORBIS_MAP_EXCL) && !range_free(addr, size, &next))
            rc = RL_ORBIS_ENOMEM;
        else if (!replaceable(addr, size, false))
            rc = RL_ORBIS_ENOMEM;
        else
            a = addr;
    } else {
        uint64_t next = 0;
        if (addr && addr % RL_ORBIS_PAGE == 0 && addr % align == 0 && addr >= g_mmap_lo && addr + size <= g_mmap_hi &&
            range_free(addr, size, &next))
            a = addr;
        else
            a = find_gap(g_mmap_lo, g_mmap_hi, size, align);
        if (!a)
            rc = RL_ORBIS_ENOMEM;
    }
    if (rc == 0) {
        if (rl_vm_set(&g_vm, a, size, RL_VM_RW, tag, RL_VM_FRESH) != 0)
            rc = RL_ORBIS_ENOMEM;
    }
    pthread_mutex_unlock(&g_lock);
    if (rc)
        return rc;
    if (!anon) {
        uint8_t *buf = malloc(size);
        if (!buf) {
            rl_orbis_munmap(a, size);
            return RL_ORBIS_ENOMEM;
        }
        int64_t n = rl_orbis_fd_pread(fd, buf, size, (uint64_t)off);
        if (n < 0) {
            free(buf);
            rl_orbis_munmap(a, size);
            return (int)-n;
        }
        rl_fast_writer_notice(a, (size_t)n, "history file fill");
        rl_vm_kernel_write(&g_vm, a, buf, (uint64_t)n);
        free(buf);
    }
    pthread_mutex_lock(&g_lock);
    wait_for_address(a, size);
    rc = rl_vm_set(&g_vm, a, size, perm_of((uint32_t)prot), tag, RL_VM_KEEP) != 0 ? RL_ORBIS_ENOMEM : 0;
    pthread_mutex_unlock(&g_lock);
    if (rc) {
        rl_orbis_munmap(a, size);
        return rc;
    }
    *out = a;
    return 0;
}

static const char *flex_name_find(uint64_t tag)
{
    for (flex_name *n = g_flex_names; n; n = n->next)
        if (n->tag == tag)
            return n->text;
    return NULL;
}

void rl_orbis_flex_names_reset(void)
{
    pthread_mutex_lock(&g_lock);
    while (g_flex_names) {
        flex_name *n = g_flex_names;
        g_flex_names = n->next;
        free(n);
    }
    pthread_mutex_unlock(&g_lock);
}

static void flex_names_prune(uint64_t addr, uint64_t end)
{
    for (flex_name **p = &g_flex_names; *p;) {
        flex_name *n = *p;
        bool live = addr >= n->end || end <= n->start;
        for (uint64_t a = n->start; !live && a < n->end;) {
            rl_vm_block b = rl_vm_query(&g_vm, a);
            live = (b.tag & ~FLEX_PROT_MASK) == n->tag;
            a = b.addr + b.size;
        }
        if (live) {
            p = &n->next;
        } else {
            *p = n->next;
            free(n);
        }
    }
}

static void direct_link(direct_view *v)
{
    virtual_spans = span_insert(virtual_spans, &v->span, v->addr, v->size);
    ++v->alloc->live_views;
    v->next = g_direct_views;
    v->link = &g_direct_views;
    if (v->next)
        v->next->link = &v->next;
    g_direct_views = v;
}

static void direct_unlink(direct_view *v)
{
    virtual_spans = span_remove(virtual_spans, v->addr);
    --v->alloc->live_views;
    *v->link = v->next;
    if (v->next)
        v->next->link = v->link;
}

static int unmap_direct(uint64_t addr, uint64_t size, bool *found)
{
    direct_view *v = (direct_view *)span_overlap(virtual_spans, addr, size);
    if (!v)
        return 0;
    *found = true;
    const uint64_t end = addr + size, limit = v->addr + v->size;
    direct_view *right = NULL;
    if (addr != v->addr || size != v->size) {
        rl_vm_block b;
        if (!g_ps5_space || addr < v->addr || end > limit || v->gpu_only ||
            ((addr | size) & (g_vm.host_page - 1)) || !rl_vm_uniform(&g_vm, v->addr, v->size, &b) ||
            ((b.tag >> FLEX_PROT_SHIFT) & ~(RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE)))
            return RL_ORBIS_EOPNOTSUPP;
        if (addr > v->addr && end < limit) {
            right = calloc(1, sizeof *right);
            if (!right)
                return RL_ORBIS_ENOMEM;
        }
    }
    if (rl_vm_set(&g_vm, addr, size, RL_VM_NONE, 0, v->gpu_only ? RL_VM_KEEP : RL_VM_DISCARD)) {
        free(right);
        return RL_ORBIS_EIO;
    }
    if (addr > v->addr || end < limit)
        virtual_spans = span_remove(virtual_spans, v->addr);
    if (right) {
        *right = (direct_view){ .alloc = v->alloc, .addr = end, .size = limit - end,
            .offset = v->offset + (end - v->addr), .next = v->next, .link = &v->next };
        if (right->next)
            right->next->link = &right->next;
        v->next = right;
        ++v->alloc->live_views;
        virtual_spans = span_insert(virtual_spans, &right->span, end, right->size);
    }
    if (addr > v->addr || end < limit) {
        if (addr > v->addr) {
            v->size = addr - v->addr;
        } else {
            v->addr = end;
            v->offset += size;
            v->size -= size;
        }
        virtual_spans = span_insert(virtual_spans, &v->span, v->addr, v->size);
        return 0;
    }
    direct_unlink(v);
    free(v);
    return 0;
}

int rl_orbis_munmap(uint64_t addr, uint64_t len)
{
    if (addr % RL_ORBIS_PAGE || len == 0)
        return RL_ORBIS_EINVAL;
    uint64_t size = page_up(len);
    if (size < len)
        return RL_ORBIS_EINVAL;
    if (!fixed_user_range(addr, size))
        return fixed_range_error();
    pthread_mutex_lock(&g_lock);
    wait_for_address(addr, size);
    bool direct = false;
    int rc = unmap_direct(addr, size, &direct);
    if (direct) {
        pthread_mutex_unlock(&g_lock);
        return rc;
    }
    if (empty_backing(addr, size, true))
        rc = rl_vm_set(&g_vm, addr, size, RL_VM_NONE, 0, RL_VM_KEEP) ? RL_ORBIS_ENOMEM : 0;
    else if (!replaceable(addr, size, true))
        rc = RL_ORBIS_EINVAL;
    else if (rl_vm_set(&g_vm, addr, size, RL_VM_NONE, 0, RL_VM_DISCARD) != 0)
        rc = RL_ORBIS_ENOMEM;
    else
        flex_names_prune(addr, addr + size);
    pthread_mutex_unlock(&g_lock);
    return rc;
}

static const char *raw_mmap(rl_orbis_call *k, int64_t *result)
{
    const uint32_t prot = (uint32_t)k->a[2], flags = (uint32_t)k->a[3];
    const uint32_t allowed = RL_ORBIS_MAP_SHARED | RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_FIXED | RL_ORBIS_MAP_ANON |
                             ORBIS_MAP_EXCL;
    const uint32_t cpu = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_EXEC;
    const int fd = (int32_t)k->a[4];
    const int64_t off = (int64_t)k->a[5];
    const bool anon = (flags & RL_ORBIS_MAP_ANON) != 0;
    if ((flags & ~allowed) || (prot & ~cpu) || ((flags & ORBIS_MAP_EXCL) && !g_ps5_space))
        return "mmap: unmodeled mapping or protection flags";
    const uint32_t sharing = flags & (RL_ORBIS_MAP_SHARED | RL_ORBIS_MAP_PRIVATE);
    if (!k->a[1] || ((flags & ORBIS_MAP_EXCL) && !(flags & RL_ORBIS_MAP_FIXED)) ||
        sharing == (RL_ORBIS_MAP_SHARED | RL_ORBIS_MAP_PRIVATE) ||
        (anon ? fd != -1 || off != 0 : !sharing || off < 0)) {
        *result = -RL_ORBIS_EINVAL;
        return NULL;
    }
    if (!anon && fd < 0) {
        *result = -RL_ORBIS_EBADF;
        return NULL;
    }
    if (!anon && (sharing == RL_ORBIS_MAP_SHARED || (uint64_t)off % RL_ORBIS_PAGE))
        return "mmap: shared file backing or unaligned file offset is not modeled";
    if (!anon && (flags & ORBIS_MAP_EXCL))
        return "mmap: exclusive file backing is not modeled";
    uint64_t out = 0;
    const int e = rl_orbis_mmap(k->a[0], k->a[1], (int)prot, (int)flags, fd, off, &out);
    *result = e ? -e : (int64_t)out;
    return NULL;
}

static const char *raw_protect(uint64_t addr, uint64_t size, uint32_t prot, int64_t *result)
{
    const uint32_t cpu = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_EXEC;
    if (prot & ~cpu)
        return "mprotect: unmodeled protection flags";
    pthread_mutex_lock(&g_lock);
    wait_for_address(addr, size);
    const uint64_t end = addr + size;
    uint64_t tag = 0;
    for (uint64_t p = addr; p < end;) {
        const rl_vm_block b = rl_vm_query(&g_vm, p);
        if (!b.tag) {
            *result = -RL_ORBIS_EINVAL;
            pthread_mutex_unlock(&g_lock);
            return NULL;
        }
        if ((tag && b.tag != tag) ||
            (b.tag != RL_ORBIS_TAG_MMAP && (b.tag != RL_ORBIS_TAG_FILE || (prot & ~RL_ORBIS_PROT_READ)))) {
            pthread_mutex_unlock(&g_lock);
            return "mprotect: raw protection for this backing is not modeled";
        }
        tag = b.tag;
        p = b.addr + b.size;
    }
    *result = size && rl_vm_set(&g_vm, addr, size, perm_of(prot), tag, RL_VM_KEEP) ? -RL_ORBIS_ENOMEM : 0;
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

static int64_t msync_unmapped(void) { return g_ps5_space ? -RL_ORBIS_ENOMEM : -RL_ORBIS_EINVAL; }

static const char *raw_msync(uint64_t addr, uint64_t size, uint32_t flags, int64_t *result)
{
    if (flags == (ORBIS_MS_ASYNC | ORBIS_MS_INVALIDATE)) {
        *result = -RL_ORBIS_EINVAL;
        return NULL;
    }
    if (flags != 0 && flags != ORBIS_MS_ASYNC)
        return "msync: invalidation or nonstandard flags are not modeled";
    pthread_mutex_lock(&g_lock);
    bool unmodeled = false;
    const uint64_t end = addr + (size ? size : 1);
    for (uint64_t p = addr; p < end;) {
        const rl_vm_block b = rl_vm_query(&g_vm, p);
        if (!b.tag || is_reservation(b.tag)) {
            *result = msync_unmapped();
            pthread_mutex_unlock(&g_lock);
            return NULL;
        }
        unmodeled |= b.tag != RL_ORBIS_TAG_MMAP;
        p = b.addr + b.size;
    }
    pthread_mutex_unlock(&g_lock);
    if (unmodeled)
        return "msync: non-anonymous backing is not modeled";
    *result = 0;
    return NULL;
}

const char *rl_orbis_sys_vm(rl_orbis_call *k, uint32_t nr, int64_t *result)
{
    if (nr == 477)
        return raw_mmap(k, result);
    const uint64_t offset = k->a[0] % RL_ORBIS_PAGE;
    const uint64_t addr = k->a[0] - offset, len = k->a[1];
    if ((nr == 73 && !len) || len > UINT64_MAX - offset - (RL_ORBIS_PAGE - 1)) {
        *result = -RL_ORBIS_EINVAL;
        return NULL;
    }
    const uint64_t size = page_up(len + offset);
    if (!fixed_user_range(addr, size)) {
        *result = nr == 65 ? msync_unmapped() : -RL_ORBIS_EINVAL;
        return NULL;
    }
    if (nr == 65)
        return raw_msync(addr, size, (uint32_t)k->a[2], result);
    if (nr == 74)
        return raw_protect(addr, size, (uint32_t)k->a[2], result);
    const int e = rl_orbis_munmap(addr, size);
    if (e == RL_ORBIS_EOPNOTSUPP)
        return "munmap: unsupported partial direct view unmap";
    if (e == RL_ORBIS_EIO)
        return "munmap: could not discard the direct view";
    *result = e == RL_ORBIS_FIXED_RANGE ? -RL_ORBIS_EINVAL : -e;
    return NULL;
}

int rl_orbis_madvise(uint64_t addr, uint64_t len, int advice)
{
    if (addr % RL_ORBIS_PAGE || advice < 0 || advice > 9)
        return RL_ORBIS_EINVAL;
    if (len == 0)
        return 0;
    return rl_orbis_mapped(addr, page_up(len)) ? 0 : RL_ORBIS_ENOMEM;
}

static bool user_access(uint64_t addr, size_t size, uint32_t perm)
{
    return addr && rl_orbis_guest_accessible(addr, size, perm);
}

static bool direct_align(uint64_t align)
{
    return align >= RL_ORBIS_PAGE && align <= (UINT64_C(1) << 40) && (align & (align - 1)) == 0;
}

/** Standard budget: two points on one retail base CFI-2015, firmware 13.60.
 * https://github.com/LukAlves/ps5lm-plus/blob/7158f5918a594128100d51de82019c354b6af264/docs/CONSOLE.md
 * Extended bit 22: one firmware 13.60 owner report; all three model queries returned unknown, so SKU is not independently confirmed.
 * https://github.com/sainsaji/EVO-PLAYER-PS5/issues/356#issuecomment-7786403719
 * The extension delta was measured at 1024 MiB flexible only; applying it at other sizes is an inference.
 */
uint64_t rl_orbis_memory_budget(uint64_t flexible_bytes, bool extended)
{
    const uint64_t total = (UINT64_C(12736) + (extended ? 1216u : 0u)) << 20;
    if (!flexible_bytes || flexible_bytes >= total || flexible_bytes % RL_ORBIS_PAGE)
        return 0;
    return total - flexible_bytes;
}

int rl_orbis_set_memory_parameters(uint64_t flexible_bytes, bool extended)
{
    uint64_t direct = rl_orbis_memory_budget(flexible_bytes, extended);
    if (!direct)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    int rc = g_ready || g_direct_limit ? RL_ORBIS_EBUSY : 0;
    if (!rc) {
        g_flex_limit = flexible_bytes;
        g_direct_limit = direct;
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

uint64_t rl_orbis_direct_pool(void)
{
    pthread_mutex_lock(&g_lock);
    uint64_t limit = g_direct_limit;
    pthread_mutex_unlock(&g_lock);
    return limit;
}

static bool direct_backing_fit(direct_alloc *a)
{
#if defined(__linux__)
    uint64_t page = g_vm.host_page;
    uint64_t scale = page > RL_ORBIS_PAGE ? page / RL_ORBIS_PAGE : 1;
    if (a->offset > INT64_MAX / scale)
        return false;
    a->backing_offset = a->offset * scale;
    a->backing_size = (a->size + page - 1) & ~(page - 1);
    if (a->backing_size > INT64_MAX - a->backing_offset)
        return false;
    return !rl_shm_sparse_extend(&g_direct_backing, a->backing_offset + a->backing_size);
#else
    return !rl_shm_create(&a->backing, a->size);
#endif
}

static int direct_backing_map(direct_alloc *a, uint64_t addr, uint64_t size, uint64_t inside)
{
#if defined(__linux__)
    int rc = rl_vm_map_shm_range(&g_vm, addr, size, &g_direct_backing, a->backing_offset + inside);
    if (!rc)
        a->mapped = true;
    return rc;
#else
    return rl_vm_map_shm_range(&g_vm, addr, size, &a->backing, inside);
#endif
}

#if defined(__linux__)
static uint8_t *direct_delta_view(direct_alloc *a)
{
    if (!a->delta_view && a->backing_size <= SIZE_MAX) {
        void *full = mmap(NULL, a->backing_size, PROT_READ | PROT_WRITE, MAP_SHARED,
                          g_direct_backing.fd, (off_t)a->backing_offset);
        if (full != MAP_FAILED) {
            a->delta_view = full;
            a->mapped = true;
        }
    }
    return a->delta_view;
}

static int direct_delta_unmap(direct_alloc *a)
{
    if (a->delta_view && munmap(a->delta_view, a->backing_size))
        return -1;
    a->delta_view = NULL;
    return 0;
}
#endif

static int direct_backing_release(direct_alloc *a)
{
#if defined(__linux__)
    if (direct_delta_unmap(a))
        return -1;
    return a->mapped ? rl_shm_sparse_discard(&g_direct_backing, a->backing_offset, a->backing_size) : 0;
#else
    rl_shm_destroy(&a->backing);
    return 0;
#endif
}

static int direct_allocate(uint64_t lo, uint64_t hi, uint64_t size, uint64_t align, uint32_t type, uint64_t out, bool amm_owned)
{
    if (!size || size % RL_ORBIS_PAGE || !direct_align(align) || lo >= hi || hi > INT64_MAX)
        return RL_ORBIS_EINVAL;
    if (!user_access(out, sizeof(uint64_t), RL_VM_W))
        return RL_ORBIS_EFAULT;
    pthread_mutex_lock(&g_lock);
    topology_locked(amm_owned ? SH_AMM : SH_MAP);
    if (amm_owned)
        wait_for_pin();
    if (g_direct_limit && hi > g_direct_limit)
        hi = g_direct_limit;
    direct_alloc **p = g_direct_prefix;
    if (lo < g_direct_prefix_end)
        lo = g_direct_prefix_end;
    uint64_t offset = (lo + align - 1) & ~(align - 1);
    while (*p) {
        direct_alloc *a = *p;
        if (offset <= a->offset && size <= a->offset - offset)
            break;
        uint64_t end = a->offset + a->size;
        if (offset < end)
            offset = (end + align - 1) & ~(align - 1);
        p = &a->next;
    }
    int rc = RL_ORBIS_ENOMEM;
    if (offset <= hi && size <= hi - offset) {
        direct_alloc *a = calloc(1, sizeof *a);
        if (a) {
            a->offset = offset;
            a->size = size;
            a->type = type;
            a->amm_owned = amm_owned;
            if (direct_backing_fit(a)) {
                if (rl_orbis_write(out, &offset, sizeof offset)) {
                    if (g_direct_lifetime != UINT64_MAX)
                        a->lifetime = ++g_direct_lifetime;
                    physical_spans = span_insert(physical_spans, &a->span, offset, size);
                    a->next = *p;
                    *p = a;
                    while (*g_direct_prefix && (*g_direct_prefix)->offset == g_direct_prefix_end) {
                        g_direct_prefix_end += (*g_direct_prefix)->size;
                        g_direct_prefix = &(*g_direct_prefix)->next;
                    }
                    rc = 0;
                } else {
                    direct_backing_release(a);
                    rc = RL_ORBIS_EFAULT;
                }
            }
            if (rc)
                free(a);
        }
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rl_orbis_direct_allocate(uint64_t lo, uint64_t hi, uint64_t size, uint64_t align, uint32_t type, uint64_t out)
{
    return direct_allocate(lo, hi, size, align, type, out, false);
}

int rl_orbis_amm_give(uint64_t hi, uint64_t size, uint64_t align, uint64_t out)
{
    return direct_allocate(0, hi, size, align, RL_ORBIS_DIRECT_CACHED_SHARED, out, true);
}

static int map_direct(uint64_t out, uint64_t size, uint32_t prot, uint32_t flags, uint64_t offset, uint64_t align,
                      bool gpu_only, bool reserved_gpu)
{
    if (!align)
        align = RL_ORBIS_PAGE;
    if (!size || size % RL_ORBIS_PAGE || offset % RL_ORBIS_PAGE || !direct_align(align))
        return RL_ORBIS_EINVAL;
    uint64_t addr = 0;
    if (!user_access(out, sizeof addr, RL_VM_RW) || !rl_orbis_read(out, &addr, sizeof addr))
        return RL_ORBIS_EFAULT;
    pthread_mutex_lock(&g_lock);
    topology_locked(SH_ATTACH);
    if (pin_overlaps(g_pin.physical, offset, size) ||
        ((flags & RL_ORBIS_MAP_FIXED) && pin_overlaps(g_pin.addr, addr, size))) {
        wait_for_pin();
        if (!user_access(out, sizeof addr, RL_VM_RW)) {
            pthread_mutex_unlock(&g_lock);
            return RL_ORBIS_EFAULT;
        }
    }
    direct_alloc *a = (direct_alloc *)span_overlap(physical_spans, offset, 1);
    uint64_t inside = a ? offset - a->offset : 0;
    int rc = !a || size > a->size - inside ? RL_ORBIS_EINVAL : a->amm_owned ? RL_ORBIS_EBUSY : 0;
    rl_vm_block reservation = { 0 };
    if (!rc && reserved_gpu && (!g_ps5_space || !rl_vm_uniform(&g_vm, addr, size, &reservation) ||
                            !is_reservation(reservation.tag) || reservation.perm != RL_VM_NONE))
        rc = RL_ORBIS_EOPNOTSUPP;
    if (!rc && ((inside | size) & (g_vm.host_page - 1)))
        rc = RL_ORBIS_DIRECT_HOST_PAGE;
    if (!rc && (flags & RL_ORBIS_MAP_FIXED)) {
        if (!fixed_user_range(addr, size))
            rc = fixed_range_error();
        else if (addr % align)
            rc = RL_ORBIS_EINVAL;
        else if (addr & (g_vm.host_page - 1))
            rc = RL_ORBIS_DIRECT_HOST_PAGE;
        else if (!empty_backing(addr, size, true) || (out < addr + size && addr < out + sizeof addr))
            rc = RL_ORBIS_EOPNOTSUPP;
        else if (flags & RL_ORBIS_DIRECT_NO_OVERWRITE) {
            uint64_t next;
            if (!range_free(addr, size, &next))
                rc = RL_ORBIS_EOPNOTSUPP;
        }
    } else if (!rc) {
        if (align < g_vm.host_page)
            align = g_vm.host_page;
        addr = addr >= g_mmap_lo && addr < g_mmap_hi ? find_gap(addr, g_mmap_hi, size, align) : 0;
        if (!addr)
            addr = find_gap(g_mmap_lo, g_mmap_hi, size, align);
        if (!addr)
            rc = RL_ORBIS_ENOMEM;
    }
    if (!rc) {
        uint64_t id = g_direct_view_id + 1;
        if (id >= (GPU_ONLY_VIEW >> FLEX_TAG_SHIFT)) {
            pthread_mutex_unlock(&g_lock);
            return RL_ORBIS_ENOMEM;
        }
        uint32_t effective = direct_protection(prot);
        uint64_t tag = flex_tag((id << FLEX_TAG_SHIFT) | DIRECT_TAG, effective);
        if (gpu_only)
            tag |= GPU_ONLY_VIEW;
        direct_view *v = calloc(1, sizeof *v);
        if (!v) {
            rc = RL_ORBIS_ENOMEM;
        } else if (!gpu_only && direct_backing_map(a, addr, size, inside)) {
            free(v);
            rc = RL_ORBIS_ENOMEM;
        } else if (rl_vm_set(&g_vm, addr, size, perm_of(effective), tag, RL_VM_KEEP)) {
            free(v);
            rc = RL_ORBIS_ENOMEM;
            if (!gpu_only && rl_vm_set(&g_vm, addr, size, RL_VM_NONE, 0, RL_VM_DISCARD)) {
                g_cpu_rollback_failed = true;
                rl_versions_reset_locked();
                rc = RL_ORBIS_EIO;
            }
        } else {
            g_direct_view_id = id;
            *v = (direct_view){ .alloc = a, .addr = addr, .size = size, .offset = inside, .gpu_only = gpu_only };
            direct_link(v);
            if (!rl_orbis_write(out, &addr, sizeof addr))
                rc = RL_ORBIS_EIO;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rl_orbis_direct_map(uint64_t out, uint64_t size, uint32_t prot, uint32_t flags, uint64_t offset, uint64_t align)
{
    return map_direct(out, size, prot, flags, offset, align, false, false);
}

int rl_orbis_direct_map_gpu(uint64_t out, uint64_t offset)
{
    if (!offset || offset % 0x10000)
        return RL_ORBIS_EINVAL;
    return map_direct(out, 0x10000, RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE, RL_ORBIS_MAP_FIXED,
                      offset, 0x10000, true, true);
}

int rl_orbis_direct_map2_inferred(uint64_t out, uint64_t size, uint32_t prot, uint32_t flags, uint64_t offset, uint64_t align)
{
    const bool gpu_only = (prot & RL_ORBIS_DEVICE_PROT) && !(prot & (RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE));
    return map_direct(out, size, prot, flags, offset, align, gpu_only, false);
}

#define AMM_PRT_TAG ((UINT64_C(1) << 63) | RESERVATION_TAG)

bool rl_orbis_apr_uncommitted_prt(uint64_t addr, uint64_t len)
{
    rl_vm_block block;
    return g_vm.size == RL_AMM_END && addr >= RL_AMM_START && addr < RL_AMM_END && len &&
           len <= RL_AMM_END - addr && rl_vm_uniform(&g_vm, addr, len, &block) &&
           block.tag == AMM_PRT_TAG && block.perm == RL_VM_NONE;
}

typedef struct amm_change {
    struct amm_change *prev;
    uint64_t addr, size, tag;
    uint32_t perm;
    direct_view *old, *added[2];
} amm_change;

static direct_view *amm_view(direct_alloc *a, uint64_t addr, uint64_t size, uint64_t offset)
{
    direct_view *v = calloc(1, sizeof *v);
    if (v)
        *v = (direct_view){ .alloc = a, .addr = addr, .size = size, .offset = offset };
    return v;
}

static direct_view *amm_allocate(uint64_t addr, uint64_t size)
{
    for (direct_alloc *a = g_direct_allocs; a; a = a->next) {
        if (!a->amm_owned || size > a->size)
            continue;
        for (uint64_t at = 0; at <= a->size - size;) {
            uint64_t next = at;
            for (direct_view *v = g_direct_views; v; v = v->next)
                if (v->alloc == a && v->offset < at + size && v->offset + v->size > next)
                    next = v->offset + v->size;
            if (next == at)
                return amm_view(a, addr, size, at);
            at = next;
        }
    }
    return NULL;
}

static bool amm_change_range(amm_change **log, const rl_prt_op *op)
{
    const uint64_t end = op->addr + op->len;
    for (uint64_t at = op->addr; at < end;) {
        rl_vm_block b = rl_vm_query(&g_vm, at);
        uint64_t limit = b.addr + b.size < end ? b.addr + b.size : end;
        direct_view *old = direct_view_at(at);
        direct_view *left = NULL, *right = NULL;
        uint64_t tag = AMM_PRT_TAG;
        uint32_t perm = RL_VM_NONE;
        if (op->type == RL_PRT_UNMAP) {
            if (!old) {
                if (b.tag != AMM_PRT_TAG)
                    return false;
                at = limit;
                continue;
            }
            if (!old->alloc->amm_owned)
                return false;
            const uint64_t hi = old->addr + old->size;
            if (limit > hi)
                limit = hi;
            if (at > old->addr && !(left = amm_view(old->alloc, old->addr, at - old->addr, old->offset)))
                return false;
            if (limit < hi && !(right = amm_view(old->alloc, limit, hi - limit, old->offset + limit - old->addr))) {
                free(left);
                return false;
            }
        } else {
            if (old || limit != end || b.perm != RL_VM_NONE)
                return false;
            if (!op->type) {
                if (b.tag == AMM_PRT_TAG)
                    return true;
                if (b.tag != RESERVATION_TAG)
                    return false;
            } else {
                if (b.tag != AMM_PRT_TAG || op->type != RL_ORBIS_DIRECT_CACHED_SHARED || (op->prot & ~0xf3u) ||
                    ++g_direct_view_id >= (GPU_ONLY_VIEW >> FLEX_TAG_SHIFT) || !(left = amm_allocate(at, op->len)))
                    return false;
                if (left->offset & (g_vm.host_page - 1)) {
                    free(left);
                    return false;
                }
                uint32_t prot = direct_protection(op->prot);
                perm = perm_of(prot);
                left->gpu_only = perm == RL_VM_NONE;
                tag = flex_tag((g_direct_view_id << FLEX_TAG_SHIFT) | DIRECT_TAG, prot);
                if (left->gpu_only)
                    tag |= GPU_ONLY_VIEW;
            }
        }
        if (old) {
            if (left)
                left->gpu_only = old->gpu_only;
            if (right)
                right->gpu_only = old->gpu_only;
        }
        amm_change *change = malloc(sizeof *change);
        if (!change) {
            free(left);
            free(right);
            return false;
        }
        *change = (amm_change){ *log, at, limit - at, b.tag, b.perm, old, { left, right } };
        *log = change;
        if (old)
            direct_unlink(old);
        if (left)
            direct_link(left);
        if (right)
            direct_link(right);
        if (!old && left && !left->gpu_only && direct_backing_map(left->alloc, at, limit - at, left->offset))
            return false;
        if (rl_vm_set(&g_vm, at, limit - at, perm, tag, old && !old->gpu_only ? RL_VM_DISCARD : RL_VM_KEEP))
            return false;
        at = limit;
    }
    return true;
}

static void amm_finish(amm_change *log, bool commit)
{
    while (log) {
        amm_change *c = log;
        log = c->prev;
        if (commit) {
            free(c->old);
        } else {
            for (unsigned i = 0; i < 2; ++i) {
                if (c->added[i]) {
                    direct_unlink(c->added[i]);
                    free(c->added[i]);
                }
            }
            if (c->old) {
                direct_link(c->old);
                if (!c->old->gpu_only && direct_backing_map(c->old->alloc, c->addr, c->size, c->old->offset + c->addr - c->old->addr))
                    rl_orbis_stop("orbis-ampr", "cannot restore AMM backing");
            }
            if (rl_vm_set(&g_vm, c->addr, c->size, c->perm, c->tag, c->old ? RL_VM_KEEP : RL_VM_DISCARD))
                rl_orbis_stop("orbis-ampr", "cannot restore AMM reservation");
        }
        free(c);
    }
}

bool rl_orbis_prt_transaction(const rl_prt_op *ops, unsigned count, const rl_prt_output *out, unsigned n)
{
    if (!count && !n)
        return true;
    if ((count && !ops) || (n && !out) || count > RL_PRT_MAX || n > RL_PRT_MAX + 2 ||
        !g_ps5_space || g_vm.size != RL_AMM_END)
        return false;
    pthread_mutex_lock(&g_lock);
    topology_locked(SH_AMM);
    wait_for_pin();
    const uint64_t saved = g_direct_view_id;
    uint64_t originals[RL_PRT_MAX + 2];
    amm_change *log = NULL;
    bool ok = true;
    for (unsigned i = 0; ok && i < n; ++i) {
        const rl_prt_output *o = out + i;
        ok = (o->size == 4 || o->size == 8) && o->addr < RL_AMM_START && !(o->addr & (o->size - 1)) &&
             user_access(o->addr, o->size, RL_VM_RW) && rl_orbis_read(o->addr, originals + i, o->size);
    }
    for (unsigned i = 0; ok && i < count; ++i) {
        const rl_prt_op *op = ops + i;
        ok = op->addr >= RL_AMM_START && op->addr < RL_AMM_END && op->len && op->len <= RL_AMM_END - op->addr &&
             !((op->addr | op->len) & (RL_ORBIS_PAGE - 1)) &&
             !((op->addr | op->len) & (g_vm.host_page - 1)) && amm_change_range(&log, op);
    }
    unsigned done = 0;
    for (; ok && done < n; ++done) {
        const rl_prt_output *o = out + done;
        if (o->size == 4) {
            const uint32_t v = (uint32_t)o->value;
            ok = rl_orbis_write(o->addr, &v, sizeof v);
        } else {
            ok = rl_orbis_write(o->addr, &o->value, sizeof o->value);
        }
    }
    if (!ok) {
        while (done) {
            --done;
            if (!rl_orbis_write(out[done].addr, originals + done, out[done].size))
                rl_orbis_stop("orbis-ampr", "cannot restore AMM output");
        }
        g_direct_view_id = saved;
    }
    amm_finish(log, ok);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

bool rl_orbis_prt_apply(const rl_prt_op *ops, unsigned count)
{
    return count && rl_orbis_prt_transaction(ops, count, NULL, 0);
}

static uint32_t direct_type_at(const direct_view *v, uint64_t addr)
{
    if (v->gpu_only)
        return RL_ORBIS_DIRECT_CACHED_SHARED;
    const direct_alloc *a = v->alloc;
    return a->page_types ? a->page_types[(v->offset + addr - v->addr) / RL_ORBIS_PAGE] : a->type;
}

static bool image_gpu_access_locked(uint64_t addr, size_t size, uint32_t need);

const char *rl_orbis_dma_ranges(uint64_t src, uint64_t dst, size_t bytes, bool immediate)
{
    if (!bytes || bytes > 0x3ffffff || !dst || dst > (UINT64_C(1) << 48) - bytes ||
        (!immediate && (!src || src > (UINT64_C(1) << 48) - bytes)))
        return "invalid DMA_DATA address";
    if (!immediate && src < dst + bytes && dst < src + bytes)
        return "unverified DMA_DATA overlap";
    if (!immediate && (!rl_orbis_image_gpu_access(src, bytes, RL_ORBIS_PROT_GPU_READ) || !rl_orbis_guest_accessible(src, bytes, RL_VM_R)))
        return "unreadable DMA_DATA source";
    pthread_mutex_lock(&g_lock);
    fragment_write_locked(dst, bytes);
    bool writable = image_gpu_access_locked(dst, bytes, RL_ORBIS_PROT_GPU_WRITE);
    pthread_mutex_unlock(&g_lock);
    if (!writable || !rl_orbis_guest_accessible(dst, bytes, RL_VM_W))
        return "unwritable DMA_DATA destination";
    pthread_mutex_lock(&g_lock);
    const direct_view *a = immediate ? NULL : (direct_view *)span_overlap(virtual_spans, src, bytes);
    const direct_view *b = (direct_view *)span_overlap(virtual_spans, dst, bytes);
    const char *why = NULL;
    if ((a && (src < a->addr || src + bytes > a->addr + a->size)) ||
        (b && (dst < b->addr || dst + bytes > b->addr + b->size))) {
        why = "DMA_DATA crosses a direct view";
    } else if (a && b && a->alloc == b->alloc) {
        uint64_t from = a->offset + (src - a->addr), to = b->offset + (dst - b->addr);
        if (from < to + bytes && to < from + bytes)
            why = "unverified DMA_DATA physical overlap";
    }
    static bool warned;
    bool report = !why && !warned;
    warned |= report;
    pthread_mutex_unlock(&g_lock);
    if (report)
        rl_log(RL_LOG_WARN, "orbis-assume", "AGC transfer: LOCAL ONLY; inferred synchronous memory operation");
    return why;
}

bool rl_orbis_direct_view_info(uint64_t addr, uint32_t *type, uint32_t *protection)
{
    pthread_mutex_lock(&g_lock);
    direct_view *v = direct_view_at(addr);
    bool found = v != NULL;
    if (found) {
        if (type)
            *type = direct_type_at(v, addr);
        if (protection)
            *protection = (uint32_t)(rl_vm_query(&g_vm, addr).tag >> FLEX_PROT_SHIFT);
    }
    pthread_mutex_unlock(&g_lock);
    return found;
}

typedef struct backing_interval {
    uint64_t start, end;
} backing_interval;

static int by_backing_start(const void *a, const void *b)
{
    const backing_interval *x = a, *y = b;
    return (x->start > y->start) - (x->start < y->start);
}

static int by_run_address(const void *a, const void *b)
{
    const rl_orbis_direct_run *x = a, *y = b;
    return (x->addr > y->addr) - (x->addr < y->addr);
}

static size_t backing_union(backing_interval *ranges, size_t n)
{
    qsort(ranges, n, sizeof *ranges, by_backing_start);
    size_t used = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!used || ranges[i].start > ranges[used - 1].end)
            ranges[used++] = ranges[i];
        else if (ranges[i].end > ranges[used - 1].end)
            ranges[used - 1].end = ranges[i].end;
    }
    return used;
}

static size_t first_overlap(const backing_interval *ranges, size_t n, uint64_t start)
{
    size_t lo = 0;
    while (lo < n) {
        size_t mid = lo + (n - lo) / 2;
        if (ranges[mid].end <= start)
            lo = mid + 1;
        else
            n = mid;
    }
    return lo;
}

static rl_orbis_direct_result direct_planes_locked(const rl_fragment_span *planes, unsigned plane_count,
                                                    backing_interval *ranges, rl_orbis_direct_run *runs,
                                                    size_t capacity, size_t *count)
{
    size_t n = 0;
    for (unsigned k = 0; k < plane_count; ++k) {
        uint64_t addr = planes[k].addr, size = planes[k].size;
        if (!size || addr >= g_vm.size || size > g_vm.size - addr)
            return RL_DIRECT_RANGE;
        for (uint64_t at = addr; at < addr + size;) {
            const direct_view *v = direct_view_at(at);
            if (!v)
                return RL_DIRECT_NOT_DIRECT;
            if (v->alloc->amm_owned)
                return RL_DIRECT_AMM;
            if (!v->alloc->lifetime)
                return RL_DIRECT_NO_ID;
            if (n == capacity)
                return RL_DIRECT_CAPACITY;
            uint64_t next = v->span.end < addr + size ? v->span.end : addr + size;
            uint64_t start = v->alloc->offset + v->offset + (at - v->addr);
            ranges[n++] = (backing_interval){ start, start + (next - at) };
            at = next;
        }
    }
    n = backing_union(ranges, n);
    size_t used = 0;
    for (const direct_view *v = g_direct_views; v; v = v->next) {
        uint64_t start = v->alloc->offset + v->offset, end = start + v->size;
        for (size_t i = first_overlap(ranges, n, start); i < n && ranges[i].start < end; ++i) {
            uint64_t at = v->addr + (ranges[i].start > start ? ranges[i].start - start : 0);
            uint64_t limit = v->addr + ((ranges[i].end < end ? ranges[i].end : end) - start);
            while (at < limit) {
                if (used == capacity)
                    return RL_DIRECT_CAPACITY;
                rl_vm_block b = rl_vm_query(&g_vm, at);
                if ((b.tag & FLEX_TAG_MASK) != DIRECT_TAG || !!(b.tag & GPU_ONLY_VIEW) != v->gpu_only ||
                    at < b.addr || at - b.addr >= b.size || (v->gpu_only && b.perm != RL_VM_NONE))
                    return RL_DIRECT_INCONSISTENT;
                uint64_t next = b.addr + b.size < limit ? b.addr + b.size : limit;
                runs[used++] = (rl_orbis_direct_run){
                    .addr = at, .size = next - at, .lifetime = v->alloc->lifetime, .offset = v->offset + (at - v->addr),
                    .view = (b.tag & (GPU_ONLY_VIEW - 1)) >> FLEX_TAG_SHIFT, .perm = b.perm,
                    .protection = (uint32_t)(b.tag >> FLEX_PROT_SHIFT), .gpu_only = v->gpu_only
                };
                at = next;
            }
        }
    }
    *count = used;
    return RL_DIRECT_OK;
}

static rl_orbis_direct_result direct_identity_locked(uint64_t addr, uint64_t size, backing_interval *ranges,
                                                      rl_orbis_direct_run *runs, size_t capacity, size_t *count)
{
    const rl_fragment_span plane = { addr, size };
    return direct_planes_locked(&plane, 1, ranges, runs, capacity, count);
}

static rl_orbis_direct_result pin_locked(uint64_t addr, uint64_t size, rl_orbis_direct_run *runs, size_t n,
                                          uint64_t *token)
{
    if (!n)
        return RL_DIRECT_INCONSISTENT;
    if (g_pin_serial == UINT64_MAX)
        return RL_DIRECT_NO_ID;
    if (__atomic_load_n(&g_vm.host_import_hook, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_vm.change_hook, __ATOMIC_ACQUIRE) ||
        rl_cw_host_masked(&g_vm, addr, size))
        return RL_DIRECT_OBSERVER;
    qsort(runs, n, sizeof *runs, by_run_address);
    for (size_t i = 0; i < n; ++i)
        if (!runs[i].gpu_only || runs[i].perm != RL_VM_NONE)
            return RL_DIRECT_CPU;
    uint64_t next = addr;
    for (size_t i = 0; i < n; ++i) {
        const rl_orbis_direct_run *r = runs + i;
        if (r->addr != next || r->size > addr + size - next)
            return RL_DIRECT_ALIAS;
        if (r->lifetime != runs[0].lifetime || r->offset != runs[0].offset + (next - addr))
            return RL_DIRECT_FRAGMENTED;
        if (r->protection != (RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE))
            return RL_DIRECT_RIGHTS;
        if (!r->view || rl_vm_query(&g_vm, next).linked_exec)
            return RL_DIRECT_OBSERVER;
        next += r->size;
    }
    if (next != addr + size)
        return RL_DIRECT_INCONSISTENT;
    if (!token)
        return RL_DIRECT_OK;
    if (g_cpu_rollback_failed)
        return RL_DIRECT_CPU;
    const direct_alloc *a = direct_view_at(addr)->alloc;
#if defined(__linux__)
    if (a->delta_view || g_delta_unmap_failed)
        return RL_DIRECT_ALIAS;
#endif
    g_pin = (direct_pin){ ++g_pin_serial, addr, size, a->offset + runs[0].offset };
    *token = g_pin.token;
    return RL_DIRECT_OK;
}

void rl_pair_vm(rl_pair_job *job, const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, bool finish)
{
    static backing_interval ranges[PAIR_LIMIT];
    static rl_pair_maps maps;
    const rl_orbis_color *c = d->color;
    pthread_mutex_lock(&g_lock);
    maps.fail = 0;
    if (g_pin.token || g_pin_waiters)
        maps.fail |= PAIR_BUSY;
    if (g_pin_serial == UINT64_MAX)
        maps.fail |= PAIR_SERIAL;
    bool hooked = __atomic_load_n(&g_vm.host_import_hook, __ATOMIC_ACQUIRE) ||
                  __atomic_load_n(&g_vm.change_hook, __ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < 2; i++) {
        uint64_t addr = i ? c->dcc_base : c->image.address;
        uint64_t size = i ? c->dcc_bytes : (uint64_t)c->image.pitch * c->image.storage_rows;
        rl_pair_plane *s = &maps.plane[i];
        *s = (rl_pair_plane){ 0 };
        if (i && !size && !addr)
            continue;
        rl_orbis_direct_run *runs = maps.runs[i];
        size_t n = 0;
        s->status = direct_identity_locked(addr, size, ranges, runs, PAIR_LIMIT, &n);
        if (s->status != RL_DIRECT_OK || !n) {
            maps.fail |= PAIR_IDENTITY;
            continue;
        }
        s->runs = (unsigned)n;
        qsort(runs, n, sizeof *runs, by_run_address);
        const direct_view *v = direct_view_at(addr);
        uint64_t offset = v->offset + (addr - v->addr);
        uint64_t next = addr;
        for (size_t k = 0; k < n; k++) {
            const rl_orbis_direct_run *r = runs + k;
            rl_vm_block b = rl_vm_query(&g_vm, r->addr);
            s->cpu += !r->gpu_only || r->perm != RL_VM_NONE;
            s->rights += r->protection != (RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE);
            s->executable += !!(r->perm & RL_VM_X) || b.linked_exec;
            s->watched += hooked || !r->view || rl_cw_host_masked(&g_vm, r->addr, r->size) ||
                          rl_cw_host_code_guarded(&g_vm, r->addr, r->size);
            if (r->addr >= addr && r->addr - addr < size) {
                if (r->addr != next || r->size > addr + size - r->addr || r->lifetime != v->alloc->lifetime ||
                    r->offset != offset + (r->addr - addr))
                    maps.fail |= PAIR_FRAGMENTED;
                next = r->addr + r->size;
            } else if (r->lifetime == v->alloc->lifetime && r->offset == offset && r->size == size) {
                s->duplicates++;
            } else {
                s->partial++;
            }
        }
        if (next != addr + size)
            maps.fail |= PAIR_FRAGMENTED;
        if (s->partial)
            maps.fail |= PAIR_PARTIAL;
        if (s->cpu)
            maps.fail |= PAIR_CPU;
        if (s->rights)
            maps.fail |= PAIR_RIGHTS;
        if (s->executable)
            maps.fail |= PAIR_EXEC;
        if (s->watched)
            maps.fail |= PAIR_WATCH;
    }
    for (unsigned i = 0; i < maps.plane[0].runs; i++) {
        const rl_orbis_direct_run *r = &maps.runs[0][i];
        if (c->dcc_bytes && (r->addr < c->dcc_base ? c->dcc_base - r->addr < r->size : r->addr - c->dcc_base < c->dcc_bytes))
            maps.fail |= PAIR_PLANES;
    }
    rl_pair_snapshot(job, p, d, finish, &maps);
    pthread_mutex_unlock(&g_lock);
}

void rl_shadow_load(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors)
{
    uint64_t addr = d->color[0].image.address;
    pthread_mutex_lock(&g_lock);
    const direct_view *v = direct_view_at(addr);
    rl_shadow_match(p, d, colors, v ? v->alloc->lifetime : 0, v ? v->offset + (addr - v->addr) : 0);
    pthread_mutex_unlock(&g_lock);
}

void rl_shadow_snapshot(const rl_orbis_pm4 *p, const rl_orbis_color *c, uint64_t bytes)
{
    enum { LIMIT = 1024 };
    static const rl_shadow_kind reasons[] = {
        [RL_DIRECT_OK] = SH_OPEN, [RL_DIRECT_RANGE] = SH_RANGE, [RL_DIRECT_NOT_DIRECT] = SH_NOT_DIRECT,
        [RL_DIRECT_AMM] = SH_AMM_OWNED, [RL_DIRECT_NO_ID] = SH_NO_ID, [RL_DIRECT_INCONSISTENT] = SH_INCONSISTENT,
        [RL_DIRECT_CAPACITY] = SH_CAPACITY, [RL_DIRECT_NO_MEMORY] = SH_NO_MEMORY, [RL_DIRECT_BUSY] = SH_BUSY,
        [RL_DIRECT_CPU] = SH_CPU, [RL_DIRECT_RIGHTS] = SH_RIGHTS, [RL_DIRECT_ALIAS] = SH_ALIAS,
        [RL_DIRECT_FRAGMENTED] = SH_FRAGMENTED, [RL_DIRECT_OBSERVER] = SH_OBSERVER
    };
    backing_interval *ranges = malloc(LIMIT * sizeof *ranges);
    rl_orbis_direct_run *runs = malloc(LIMIT * sizeof *runs);
    uint64_t addr = c->image.address;
    size_t n = 0;
    pthread_mutex_lock(&g_lock);
    rl_orbis_direct_result result = !runs || !ranges ? RL_DIRECT_NO_MEMORY :
        g_pin.token || g_pin_waiters ? RL_DIRECT_BUSY : direct_identity_locked(addr, bytes, ranges, runs, LIMIT, &n);
    if (result == RL_DIRECT_OK)
        result = pin_locked(addr, bytes, runs, n, NULL);
    bool ok = result == RL_DIRECT_OK;
    rl_shadow_admit(p, c, bytes, (unsigned)result < sizeof reasons / sizeof *reasons ? reasons[result] : SH_UNKNOWN,
                    ok ? runs[0].lifetime : 0, ok ? runs[0].offset : 0);
    pthread_mutex_unlock(&g_lock);
    free(runs);
    free(ranges);
}

static rl_orbis_direct_result direct_snapshot(uint64_t addr, uint64_t size, rl_orbis_direct_run *runs,
                                               size_t capacity, size_t *count, uint64_t *token)
{
    if (!count)
        return RL_DIRECT_RANGE;
    *count = 0;
    if (!runs || !capacity || capacity > SIZE_MAX / sizeof *runs)
        return RL_DIRECT_CAPACITY;
    backing_interval *ranges = malloc(capacity * sizeof *ranges);
    if (!ranges)
        return RL_DIRECT_NO_MEMORY;
    pthread_mutex_lock(&g_lock);
    rl_orbis_direct_result result = token && (g_pin.token || g_pin_waiters) ? RL_DIRECT_BUSY :
        direct_identity_locked(addr, size, ranges, runs, capacity, count);
    if (token && result == RL_DIRECT_OK) {
        result = pin_locked(addr, size, runs, *count, token);
        if (result != RL_DIRECT_OK)
            *count = 0;
    }
    pthread_mutex_unlock(&g_lock);
    free(ranges);
    if (!token && result == RL_DIRECT_OK)
        qsort(runs, *count, sizeof *runs, by_run_address);
    return result;
}

rl_orbis_direct_result rl_orbis_direct_identity(uint64_t addr, uint64_t size, rl_orbis_direct_run *runs,
                                                size_t capacity, size_t *count)
{
    return direct_snapshot(addr, size, runs, capacity, count, NULL);
}

rl_orbis_direct_result rl_orbis_direct_pin(uint64_t addr, uint64_t size, rl_orbis_direct_run *runs,
                                          size_t capacity, size_t *count, uint64_t *token)
{
    if (!token)
        return RL_DIRECT_RANGE;
    *token = 0;
    return direct_snapshot(addr, size, runs, capacity, count, token);
}

bool rl_orbis_direct_closing(uint64_t token)
{
    pthread_mutex_lock(&g_lock);
    bool closing = token && token == g_pin.token && g_pin_waiters;
    pthread_mutex_unlock(&g_lock);
    return closing;
}

bool rl_orbis_direct_unpin(uint64_t token)
{
    pthread_mutex_lock(&g_lock);
    bool held = token && token == g_pin.token;
    if (held) {
        g_pin = (direct_pin){ 0 };
        pthread_cond_broadcast(&g_pin_changed);
    }
    pthread_mutex_unlock(&g_lock);
    return held;
}

int rl_orbis_direct_release(uint64_t offset, uint64_t size)
{
    pthread_mutex_lock(&g_lock);
    topology_locked(SH_FREE);
    if (pin_overlaps(g_pin.physical, offset, size))
        wait_for_pin();
    direct_alloc **p = &g_direct_allocs;
    while (*p && !(offset >= (*p)->offset && offset - (*p)->offset < (*p)->size))
        p = &(*p)->next;
    direct_alloc *a = *p;
    int rc = !a ? RL_ORBIS_EINVAL : (offset != a->offset || size != a->size) ? RL_ORBIS_EOPNOTSUPP : 0;
    if (!rc && (a->live_views || a->amm_owned))
        rc = RL_ORBIS_EBUSY;
    if (!rc && direct_backing_release(a))
        rc = RL_ORBIS_EIO;
    if (!rc) {
        if (offset < g_direct_prefix_end) {
            g_direct_prefix_end = offset;
            g_direct_prefix = p;
        }
        physical_spans = span_remove(physical_spans, offset);
        *p = a->next;
        free(a->page_types);
        free(a);
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

void rl_orbis_direct_reset(void)
{
    if (g_vm.size == RL_AMM_END)
        rl_orbis_prt_reset();
    pthread_mutex_lock(&g_lock);
    topology_locked(SH_RESET);
    wait_for_pin();
    while (g_direct_views) {
        bool found = false;
        int rc = unmap_direct(g_direct_views->addr, g_direct_views->size, &found);
        if (rc || !found) {
            pthread_mutex_unlock(&g_lock);
            rl_orbis_stop("orbis-memory", "direct-memory cleanup: could not discard a live view");
        }
    }
    physical_spans = NULL;
    while (g_direct_allocs) {
        direct_alloc *a = g_direct_allocs;
        g_direct_allocs = a->next;
#if defined(__linux__)
        if (direct_delta_unmap(a)) {
            pthread_mutex_unlock(&g_lock);
            rl_orbis_stop("orbis-memory", "direct-memory cleanup: could not unmap GPU copyback view");
        }
#else
        direct_backing_release(a);
#endif
        free(a->page_types);
        free(a);
    }
#if defined(__linux__)
    rl_shm_destroy(&g_direct_backing);
#endif
    g_direct_prefix = &g_direct_allocs;
    g_direct_prefix_end = 0;
    for (unsigned i = 0; i < 2; ++i)
        while (g_image_gpu[i]) {
            image_gpu_range *r = g_image_gpu[i];
            g_image_gpu[i] = r->next;
            free(r);
        }
    g_image_gpu_assumed = false;
    g_image_headers = NULL;
    g_image_header_count = 0;
    pthread_mutex_unlock(&g_lock);
}

static int flex_range(uint64_t addr, uint64_t len, bool allow_free)
{
    for (uint64_t p = addr; p < addr + len;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        if (!b.tag) {
            if (!allow_free)
                return RL_ORBIS_ENOMEM;
        } else if (!is_flex(b.tag) && !(allow_free && is_reservation(b.tag))) {
            return RL_ORBIS_EOPNOTSUPP;
        }
        p = b.addr + b.size;
    }
    return 0;
}

int rl_orbis_reserve_range(uint64_t out, uint64_t len, bool fixed, bool no_overwrite, uint64_t align)
{
    uint64_t addr;
    if (!len || len % RL_ORBIS_PAGE || (align && (align % RL_ORBIS_PAGE || (align & (align - 1)) || align > (UINT64_C(1) << 30))))
        return RL_ORBIS_EINVAL;
    if (!align)
        align = RL_ORBIS_PAGE;
    pthread_mutex_lock(&g_lock);
    int rc = 0;
    if (!user_access(out, sizeof addr, RL_VM_RW) || !rl_orbis_read(out, &addr, sizeof addr)) {
        rc = RL_ORBIS_EFAULT;
    } else if (addr % RL_ORBIS_PAGE) {
        rc = RL_ORBIS_EINVAL;
    } else if (fixed) {
        uint64_t next;
        if (!addr)
            rc = RL_ORBIS_EOPNOTSUPP;
        else if (!fixed_user_range(addr, len) || !rl_vm_contains(&g_vm, addr, len))
            rc = fixed_range_error();
        else if (addr % align)
            rc = RL_ORBIS_EINVAL;
        else if (!range_free(addr, len, &next) && (no_overwrite || !empty_backing(addr, len, true)))
            rc = RL_ORBIS_EOPNOTSUPP;
    } else {
        addr = addr >= g_mmap_lo && addr < g_mmap_hi ? find_gap(addr, g_mmap_hi, len, align) : 0;
        if (!addr)
            addr = find_gap(g_mmap_lo, g_mmap_hi, len, align);
        if (!addr)
            rc = RL_ORBIS_ENOMEM;
    }
    if (!rc) {
        topology_locked(SH_MAP);
        uint64_t id = g_reservation_id + 1;
        if (id > (UINT64_MAX >> FLEX_TAG_SHIFT) || rl_vm_set(&g_vm, addr, len, RL_VM_NONE, (id << FLEX_TAG_SHIFT) | RESERVATION_TAG, RL_VM_KEEP)) {
            rc = RL_ORBIS_ENOMEM;
        } else if (!rl_orbis_write(out, &addr, sizeof addr)) {
            rc = rl_vm_set(&g_vm, addr, len, RL_VM_NONE, 0, RL_VM_KEEP) ? RL_ORBIS_EIO : RL_ORBIS_EFAULT;
        } else {
            g_reservation_id = id;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rl_orbis_flex_map(uint64_t out, uint64_t len, uint32_t prot, bool fixed, bool no_overwrite, const char *name)
{
    if (!len || len % RL_ORBIS_PAGE)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    int rc = 0, content = RL_VM_FRESH;
    uint64_t addr = 0, next = 0;
    if (!user_access(out, sizeof addr, RL_VM_RW) || !rl_orbis_read(out, &addr, sizeof addr)) {
        rc = RL_ORBIS_EFAULT;
    } else if (fixed) {
        if (!fixed_user_range(addr, len))
            rc = fixed_range_error();
        else if (addr % RL_ORBIS_PAGE)
            rc = RL_ORBIS_EINVAL;
        else {
            bool occupied = !range_free(addr, len, &next);
            if (occupied && no_overwrite)
                rc = RL_ORBIS_ENOMEM;
            else if (out < addr + len && addr < out + sizeof addr)
                rc = RL_ORBIS_EOPNOTSUPP;
            else
                rc = flex_range(addr, len, true);
            if (occupied && !empty_backing(addr, len, true))
                content = RL_VM_DISCARD;
        }
    } else {
        if (addr >= g_mmap_lo && addr < g_mmap_hi)
            addr = find_gap(addr, g_mmap_hi, len, RL_ORBIS_PAGE);
        else
            addr = 0;
        if (!addr)
            addr = find_gap(g_mmap_lo, g_mmap_hi, len, RL_ORBIS_PAGE);
        if (!addr)
            rc = RL_ORBIS_ENOMEM;
    }
    if (!rc && g_flex_limit) {
        uint64_t used = 0, replaced = 0;
        for (uint64_t p = g_mmap_lo; p < g_stub_base;) {
            rl_vm_block block = rl_vm_query(&g_vm, p);
            uint64_t end = block.addr + block.size;
            if (is_flex(block.tag)) {
                used += block.size;
                uint64_t a = p > addr ? p : addr;
                uint64_t e = end < addr + len ? end : addr + len;
                if (a < e)
                    replaced += e - a;
            }
            p = end;
        }
        if (used - replaced > g_flex_limit || len > g_flex_limit - (used - replaced))
            rc = RL_ORBIS_ENOMEM;
    }
    flex_name *entry = !rc && name ? calloc(1, sizeof *entry) : NULL;
    if (!rc && ((name && !entry) || g_flex_id == ((UINT64_C(1) << (FLEX_PROT_SHIFT - FLEX_TAG_SHIFT)) - 1)))
        rc = RL_ORBIS_ENOMEM;
    topology_locked(SH_MAP);
    uint64_t tag = ((g_flex_id + 1) << FLEX_TAG_SHIFT) | FLEX_TAG;
    if (!rc && rl_vm_set(&g_vm, addr, len, perm_of(prot), flex_tag(tag, prot), content) != 0)
        rc = RL_ORBIS_ENOMEM;
    if (!rc) {
        g_flex_id++;
        if (content == RL_VM_DISCARD)
            flex_names_prune(addr, addr + len);
        if (entry) {
            entry->start = addr;
            entry->end = addr + len;
            entry->tag = tag;
            memcpy(entry->text, name, sizeof entry->text);
            entry->next = g_flex_names;
            g_flex_names = entry;
        }
        if (!rl_orbis_write(out, &addr, sizeof addr))
            rc = RL_ORBIS_EIO;
    } else {
        free(entry);
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rl_orbis_flex_protect(uint64_t addr, uint64_t len, uint32_t prot)
{
    if (!len || (addr | len) % RL_ORBIS_PAGE)
        return RL_ORBIS_EINVAL;
    if (g_ps5_space && (addr >= g_stub_base || len > g_stub_base - addr))
        return RL_ORBIS_FIXED_RANGE;
    if (addr > g_vm.size || len > g_vm.size - addr)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    wait_for_address(addr, len);
    direct_view *view = direct_view_at(addr);
    if (view) {
        int rc = RL_ORBIS_EOPNOTSUPP;
        if (!view->gpu_only && view->addr == addr && view->size == len) {
            rl_vm_block block = rl_vm_query(&g_vm, addr);
            rc = rl_vm_set(&g_vm, addr, len, perm_of(prot), flex_tag(block.tag, prot), RL_VM_KEEP) ? RL_ORBIS_ENOMEM : 0;
        }
        pthread_mutex_unlock(&g_lock);
        return rc;
    }
    int rc = flex_range(addr, len, false);
    for (uint64_t p = addr; !rc && p < addr + len;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        uint64_t end = b.addr + b.size < addr + len ? b.addr + b.size : addr + len;
        if (rl_vm_set(&g_vm, p, end - p, perm_of(prot), flex_tag(b.tag, prot), RL_VM_KEEP) != 0)
            rc = RL_ORBIS_ENOMEM;
        p = end;
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

static const char *protection_kind(uint64_t tag)
{
    switch (tag & FLEX_TAG_MASK) {
    case 0: return "unmapped";
    case DIRECT_TAG: return "direct";
    case FLEX_TAG: return "flexible";
    case RL_ORBIS_TAG_IMAGE: return "image";
    case RL_ORBIS_TAG_STACK: return "stack";
    case RL_ORBIS_TAG_GUARD: return "guard";
    case RL_ORBIS_TAG_MMAP: return "mmap";
    case RL_ORBIS_TAG_FILE: return "file";
    case RL_ORBIS_TAG_KERNEL: return "kernel";
    case RESERVATION_TAG: return "reserved";
    default: return "other mapped memory";
    }
}

static uint32_t image_gpu_at(uint64_t at, uint64_t *lo, uint64_t *hi)
{
    uint32_t prot = 0;
    for (unsigned i = 0; i < 2; ++i) {
        image_gpu_range *r = g_image_gpu[i];
        while (r && r->end <= at) {
            if (r->end > *lo)
                *lo = r->end;
            r = r->next;
        }
        if (!r)
            continue;
        if (at < r->start) {
            if (r->start < *hi)
                *hi = r->start;
        } else {
            if (r->start > *lo)
                *lo = r->start;
            if (r->end < *hi)
                *hi = r->end;
            prot |= g_image_gpu_bits[i];
        }
    }
    return prot;
}

static bool image_gpu_access_locked(uint64_t addr, size_t size, uint32_t need)
{
    if (size > UINT64_MAX - addr)
        return false;
    uint64_t end = addr + size;
    bool allowed = true;
    for (uint64_t at = addr; at < end;) {
        uint64_t lo = 0, hi = end;
        uint32_t prot = image_gpu_at(at, &lo, &hi);
        if (prot && (prot & need) != need) {
            allowed = false;
            break;
        }
        at = hi;
    }
    return allowed;
}

static bool fragment_available_locked(void);

static rl_fragment_result range_facts_locked(rl_fragment_span planes[2], rl_fragment_region *rows,
                                             size_t capacity, size_t *count)
{
    if (!fragment_available_locked())
        return RL_FRAG_OBSERVER;
    uint64_t generation = __atomic_load_n(&g_vm.map_gen, __ATOMIC_ACQUIRE);
    if (!generation || generation == UINT64_MAX)
        return RL_FRAG_INCOMPLETE;
    rl_fragment_result rc = RL_FRAG_OK;
    /** Validate both edges of a partial DCC page at the effective protection
     * granularity. Only the projection clips the checked rows to image bytes. */
    unsigned nplanes = planes[1].size ? 2 : 1;
    uint64_t mask = g_vm.host_page - 1;
    for (unsigned i = 0; i < nplanes; ++i) {
        uint64_t end = planes[i].addr + planes[i].size;
        if (end > g_vm.size || end > UINT64_MAX - mask)
            return RL_FRAG_BAD_RANGE;
        planes[i].addr &= ~mask;
        planes[i].size = ((end + mask) & ~mask) - planes[i].addr;
    }
    backing_interval *ranges = malloc(capacity * sizeof *ranges);
    rl_orbis_direct_run *runs = malloc(capacity * sizeof *runs);
    size_t n = 0;
    rl_orbis_direct_result identity = !ranges || !runs ? RL_DIRECT_NO_MEMORY :
        direct_planes_locked(planes, nplanes, ranges, runs, capacity - 1, &n);
    free(ranges);
    if (identity != RL_DIRECT_OK || !n) {
        free(runs);
        if (identity == RL_DIRECT_NO_MEMORY)
            return RL_FRAG_NO_MEMORY;
        return identity == RL_DIRECT_CAPACITY ? RL_FRAG_CAPACITY : RL_FRAG_INCOMPLETE;
    }
    const uint32_t rw = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    for (size_t i = 0; i < n; ++i) {
        const rl_orbis_direct_run *r = &runs[i];
        const direct_view *v = direct_view_at(r->addr);
        if (!v || !r->view || !r->lifetime || v->alloc->amm_owned || v->alloc->lifetime != r->lifetime ||
            r->size > v->span.end - r->addr || r->offset != v->offset + (r->addr - v->addr)) {
            rc = RL_FRAG_UNKNOWN_ID;
            break;
        }
        const direct_alloc *a = v->alloc;
        if (!r->gpu_only || r->perm != RL_VM_NONE) {
            rc = RL_FRAG_CPU_VISIBLE_ALIAS;
            break;
        }
        if ((r->addr | r->offset | r->size | v->addr | v->offset | v->size) & mask) {
            rc = RL_FRAG_SHARED_EDGE;
            break;
        }
        if (r->protection != rw || r->size > SIZE_MAX || !image_gpu_access_locked(r->addr, r->size, rw)) {
            rc = RL_FRAG_UNKNOWN_RIGHTS;
            break;
        }
        if (rl_vm_query(&g_vm, r->addr).linked_exec || rl_cw_host_masked(&g_vm, r->addr, r->size) ||
            rl_cw_host_code_guarded(&g_vm, r->addr, r->size)) {
            rc = RL_FRAG_OBSERVER;
            break;
        }
        uint64_t extent = a->size;
#if defined(__linux__)
        if (a->backing_size < extent || (a->backing_offset & mask)) {
            rc = RL_FRAG_BAD_RANGE;
            break;
        }
        bool resident = a->delta_view != NULL;
#else
        bool resident = a->backing.host != NULL;
#endif
        if (r->offset > extent || r->size > extent - r->offset) {
            rc = RL_FRAG_BAD_RANGE;
            break;
        }
        rows[i] = (rl_fragment_region){
            .mapping = *r, .allocation_size = extent, .delta_view_size = resident ? extent : 0,
            .direct = true, .isolated = true,
            .unobserved = !rl_orbis_video_observed_locked(r->addr, r->size)
        };
    }
    free(runs);
    if (generation != __atomic_load_n(&g_vm.map_gen, __ATOMIC_ACQUIRE))
        return RL_FRAG_INCOMPLETE;
    if (rc == RL_FRAG_OK)
        *count = n;
    return rc;
}

static rl_orbis_direct_result ps_span_locked(uint64_t va, size_t bytes, rl_orbis_ps_read_span *out, bool classify_cpu)
{
    const uint64_t limit = UINT64_C(1) << 48;
    if (!out || (va & 3) || !bytes ||
        va >= limit || bytes > limit - va || va >= g_vm.size || bytes > g_vm.size - va)
        return RL_DIRECT_RANGE;
    if (g_pin.token || g_pin_waiters)
        return RL_DIRECT_BUSY;
    const direct_view *v = direct_view_at(va);
    if (!v || bytes > v->span.end - va) {
        rl_vm_block b = rl_vm_query(&g_vm, v ? v->span.end : va);
        if (!b.tag || is_reservation(b.tag))
            return RL_DIRECT_UNMAPPED;
        return v ? RL_DIRECT_FRAGMENTED : RL_DIRECT_NOT_DIRECT;
    }
    const direct_alloc *a = v->alloc;
    if (a->amm_owned)
        return RL_DIRECT_AMM;
    if (!a->lifetime)
        return RL_DIRECT_NO_ID;
    if (!v->gpu_only)
        return RL_DIRECT_CPU;
    if (v->offset > a->size || v->size > a->size - v->offset)
        return RL_DIRECT_INCONSISTENT;
#if defined(__linux__)
    if (g_direct_backing.fd < 0 || a->backing_size < a->size || a->backing_offset > g_direct_backing.size ||
        a->backing_size > g_direct_backing.size - a->backing_offset)
        return RL_DIRECT_INCONSISTENT;
#else
    if (!a->backing.host || a->backing.size < a->size)
        return RL_DIRECT_INCONSISTENT;
#endif
    uint64_t view = 0;
    for (uint64_t at = va; at < va + bytes;) {
        rl_vm_block b = rl_vm_query(&g_vm, at);
        if (!b.tag || is_reservation(b.tag))
            return RL_DIRECT_UNMAPPED;
        if (at < b.addr || at - b.addr >= b.size || !gpu_direct_block(&b) || !(b.tag & GPU_ONLY_VIEW))
            return RL_DIRECT_INCONSISTENT;
        uint64_t id = (b.tag & (GPU_ONLY_VIEW - 1)) >> FLEX_TAG_SHIFT;
        if (!id)
            return RL_DIRECT_NO_ID;
        if (view && view != id)
            return RL_DIRECT_FRAGMENTED;
        view = id;
        if (!((b.tag >> FLEX_PROT_SHIFT) & RL_ORBIS_PROT_GPU_READ))
            return RL_DIRECT_RIGHTS;
        if (b.linked_exec)
            return RL_DIRECT_OBSERVER;
        at = b.addr + b.size;
    }
    if (!image_gpu_access_locked(va, bytes, RL_ORBIS_PROT_GPU_READ))
        return RL_DIRECT_RIGHTS;
    if (__atomic_load_n(&g_vm.release_hook, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_vm.host_import_hook, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_vm.change_hook, __ATOMIC_ACQUIRE) || rl_cw_any_watched(&g_vm) ||
        rl_cw_host_masked(&g_vm, va, bytes) || rl_cw_host_code_guarded(&g_vm, va, bytes) ||
        rl_orbis_video_observed_locked(va, bytes))
        return RL_DIRECT_OBSERVER;
    uint64_t offset = v->offset + (va - v->addr);
    if (a->live_views > 1) {
        for (const direct_view *x = g_direct_views; x; x = x->next)
            if (x != v && x->alloc == a && x->offset < offset + bytes && offset < x->offset + x->size)
                return classify_cpu && !x->gpu_only ? RL_DIRECT_CPU : RL_DIRECT_ALIAS;
    }
    *out = (rl_orbis_ps_read_span){ a->lifetime, view, offset, bytes };
    return RL_DIRECT_OK;
}

rl_orbis_direct_result rl_orbis_ps_read_span_locked(uint64_t va, size_t bytes, rl_orbis_ps_read_span *out)
{
    if (bytes < 4 || bytes > 64 || (bytes & (bytes - 1)))
        return RL_DIRECT_RANGE;
    return ps_span_locked(va, bytes, out, false);
}

rl_fragment_result rl_orbis_fragment_facts_locked(const rl_orbis_color *color, rl_fragment_region *rows,
                                                  size_t capacity, size_t *count)
{
    if (!count)
        return RL_FRAG_BAD_RANGE;
    *count = 0;
    if (!rows || !color || !capacity || capacity > RL_FRAG_LIMIT)
        return RL_FRAG_CAPACITY;
    if (!fragment_available_locked())
        return RL_FRAG_OBSERVER;
    rl_fragment_span planes[2];
    rl_fragment_result rc = rl_fragment_surface(color, planes);
    return rc == RL_FRAG_OK ? range_facts_locked(planes, rows, capacity, count) : rc;
}

static bool fragment_guards_clear_locked(void)
{
    const rl_fragment_projection *p = &g_fragment->value;
    for (unsigned k = 0; k < 2; ++k) {
        for (size_t i = 0; i < p->count[k]; ++i) {
            const rl_orbis_direct_run *r = &p->inverse[k][i];
            if (rl_orbis_video_observed_locked(r->addr, r->size) ||
                rl_vm_query(&g_vm, r->addr).linked_exec || rl_cw_host_masked(&g_vm, r->addr, r->size) ||
                rl_cw_host_code_guarded(&g_vm, r->addr, r->size))
                return false;
        }
    }
    return true;
}

static bool fragment_available_locked(void)
{
    return !g_cpu_rollback_failed && !g_pin.token && !g_pin_waiters && !rl_vkdev_lost() && !rl_cw_any_watched(&g_vm) &&
           !__atomic_load_n(&g_vm.release_hook, __ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&g_vm.host_import_hook, __ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&g_vm.change_hook, __ATOMIC_ACQUIRE);
}

/** Keep settings and dynamic loader locks outside the VM lock. These are
 * vetoes only: no negative result is proof of absence of observers. */
static bool fragment_modes_clear(void)
{
    const char *folder = getenv("RELIFT_ORBIS_CALLS");
    if ((folder && *folder) || rl_capture_tool())
        return false;
    rl_settings_declare_runtime();
    char first[2];
    return !rl_setting_int("debug.gdb") &&
           rl_setting_text("debug.trace_fn", RL_SOURCE_ENV, first, sizeof first) && !first[0] &&
           rl_setting_text("renderdoc.capture", RL_SOURCE_ENV, first, sizeof first) && !first[0];
}

void rl_orbis_versions_enable(bool enable)
{
    pthread_mutex_lock(&g_lock);
    rl_versions_reset_locked();
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    external_event(&external_modes);
#endif
    g_versions = enable;
    pthread_mutex_unlock(&g_lock);
}

bool rl_orbis_versions_allowed(void)
{
#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
    if (rl_shadow_on() || rl_pair_on() || rl_snapshot_active() || !fragment_modes_clear() ||
        rl_setting_bool("debug.check_marks") || rl_setting_bool("debug.gdb_wait"))
        return false;
    const char *const settings[] = { "present.capture", "present.flash", "debug.input_record", "debug.menu_shots" };
    char first[2];
    for (size_t i = 0; i < sizeof settings / sizeof *settings; ++i)
        if (!rl_setting_text(settings[i], RL_SOURCE_ENV, first, sizeof first) || first[0])
            return false;
    return true;
#else
    return false;
#endif
}

bool rl_orbis_versions_start(void)
{
    const char *value = getenv("RELIFT_ORBIS_VERSIONS");
    bool enable = value && !strcmp(value, "1") && rl_orbis_versions_allowed();
    rl_orbis_versions_enable(enable);
    return enable;
}

static bool versions_available_locked(void)
{
    if (!g_versions)
        return false;
    uint64_t map = __atomic_load_n(&g_vm.map_gen, __ATOMIC_ACQUIRE);
    if (map != g_versions_map) {
        rl_versions_reset_locked();
        g_versions_map = map;
    }
    if (!map || map == UINT64_MAX || !fragment_available_locked()) {
        rl_versions_reset_locked();
        return false;
    }
    return true;
}

static _Thread_local bool ps_versions_held;

#ifdef RL_ORBIS_TEST_LIVE_OWNER
rl_ps_external rl_ps_external_snapshot_locked(void)
{
    if (!ps_versions_held)
        return (rl_ps_external){0};
    return (rl_ps_external){
        .topology = g_pixel_topology, .map = __atomic_load_n(&g_vm.map_gen, __ATOMIC_ACQUIRE),
        .pins = g_pin_serial, .reads = external_reads, .writes = external_writes,
        .registrations = external_registrations, .modes = external_modes,
        .video = video.generation || scanout.generation
    };
}

static bool external_exhausted(rl_ps_external e)
{
    return e.topology == UINT64_MAX || !e.map || e.map == UINT64_MAX || e.pins == UINT64_MAX ||
           e.reads == UINT64_MAX || e.writes == UINT64_MAX || e.registrations == UINT64_MAX || e.modes == UINT64_MAX;
}

const char *rl_ps_external_refusal_locked(rl_ps_external before)
{
    if (rl_vkdev_lost())
        return "PS external lost";
    if (!ps_versions_held)
        return "PS external unlocked";
    rl_ps_external now = rl_ps_external_snapshot_locked();
    if (external_exhausted(before) || external_exhausted(now))
        return "PS external exhausted";
    if (before.modes != now.modes)
        return "PS external mode";
    if (before.topology != now.topology)
        return "PS external topology";
    if (before.map != now.map)
        return "PS external map";
    if (before.pins != now.pins)
        return "PS external pin";
    if (before.video || now.video || before.registrations != now.registrations)
        return "PS external video";
    if (before.writes != now.writes)
        return "PS external write";
    if (before.reads != now.reads)
        return "PS external read";
    return "PS external unsealed";
}
#endif

bool rl_ps_versions_lock(void)
{
    if (ps_versions_held || !rl_orbis_versions_allowed())
        return false;
    pthread_mutex_lock(&g_lock);
    if (!g_vm.host_page || !g_ps5_space || !versions_available_locked()) {
        pthread_mutex_unlock(&g_lock);
        return false;
    }
    ps_versions_held = true;
    return true;
}

void rl_ps_versions_unlock(void)
{
    if (ps_versions_held) {
        ps_versions_held = false;
        pthread_mutex_unlock(&g_lock);
    }
}

static bool ps_run_locked(uint64_t addr, size_t bytes, uint32_t rights, rl_orbis_ps_read_span span,
                          rl_orbis_direct_run *run)
{
    uint64_t mask = g_vm.host_page - 1, start = addr & ~mask;
    uint64_t size = ((addr + bytes + mask) & ~mask) - start;
    backing_interval range;
    size_t count = 0;
    if (direct_identity_locked(start, size, &range, run, 1, &count) != RL_DIRECT_OK || count != 1 ||
        run->addr != start || run->size != size || (run->offset & mask) || !run->gpu_only ||
        run->perm != RL_VM_NONE || run->protection != rights ||
        run->view != span.view || run->lifetime != span.lifetime || run->offset + (addr - start) != span.offset ||
        rl_orbis_video_observed_locked(start, size) || rl_cw_host_masked(&g_vm, start, size) ||
        rl_cw_host_code_guarded(&g_vm, start, size) || !image_gpu_access_locked(start, size, rights) ||
        g_versions_map != __atomic_load_n(&g_vm.map_gen, __ATOMIC_ACQUIRE))
        return false;
    run->addr = addr;
    run->offset = span.offset;
    run->size = bytes;
    return true;
}

static bool ps_interval_locked(uint64_t addr, size_t bytes, uint32_t rights, rl_orbis_direct_run *run)
{
    rl_orbis_ps_read_span span;
    if (!ps_versions_held || !versions_available_locked() ||
        (rights == RL_ORBIS_PROT_GPU_READ ? rl_orbis_ps_read_span_locked(addr, bytes, &span)
                                           : ps_span_locked(addr, bytes, &span, false)) != RL_DIRECT_OK)
        return false;
    return ps_run_locked(addr, bytes, rights, span, run);
}

static const char *ps_draw_run_locked(rl_ps_draw_range range, rl_orbis_direct_run *run)
{
    rl_orbis_ps_read_span span;
    switch (ps_span_locked(range.addr, range.bytes, &span, true)) {
    case RL_DIRECT_OK: break;
    case RL_DIRECT_NOT_DIRECT:
        return rl_vm_query(&g_vm, range.addr).perm ? "PS owner CPU visible" : "PS owner mapping";
    case RL_DIRECT_CPU: return "PS owner CPU visible";
    case RL_DIRECT_ALIAS: return "PS owner alias";
    case RL_DIRECT_OBSERVER: return "PS owner observer";
    case RL_DIRECT_RIGHTS: return "PS owner rights";
    case RL_DIRECT_AMM: return "PS owner AMM";
    default: return "PS owner mapping";
    }
    uint32_t rights = (uint32_t)(rl_vm_query(&g_vm, range.addr).tag >> FLEX_PROT_SHIFT);
    uint32_t gpu = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    if (rights != gpu && (range.target || rights != RL_ORBIS_PROT_GPU_READ))
        return "PS owner rights";
    if (!ps_run_locked(range.addr, range.bytes, rights, span, run))
        return "PS owner inverse";
    return NULL;
}

const char *rl_ps_draw_own_locked(rl_ps_draw_owner *owner, const rl_ps_draw_range *ranges, unsigned count)
{
    if (!owner)
        return "PS owner list";
    owner->count = 0;
    if (!ranges || !count || count > RL_PS_DRAW_RANGES)
        return "PS owner list";
    if (!ps_versions_held || !versions_available_locked())
        return "PS owner unavailable";
    owner->map = g_versions_map;
    uint64_t end = 0;
    for (unsigned i = 0; i < count; ++i) {
        rl_ps_draw_range range = ranges[i];
        if (range.addr < end)
            return "PS owner overlap or order";
        rl_orbis_direct_run run;
        const char *reason = ps_draw_run_locked(range, &run);
        if (reason)
            return reason;
        uint64_t token = rl_versions_record_locked(range.addr, range.bytes, &run, 1);
        if (!token)
            return "PS owner version unavailable";
        owner->ranges[i] = (rl_ps_draw_witness){ range, run.lifetime, run.view, run.offset, token };
        end = range.addr + range.bytes;
    }
    if (!versions_available_locked() || owner->map != g_versions_map)
        return "PS owner mapping changed";
    owner->count = count;
    return NULL;
}

const char *rl_ps_draw_owned_locked(const rl_ps_draw_owner *owner)
{
    if (!owner || !owner->count || owner->count > RL_PS_DRAW_RANGES)
        return "PS owner list";
    if (!ps_versions_held || !versions_available_locked())
        return "PS owner unavailable";
    if (owner->map != g_versions_map)
        return "PS owner mapping changed";
    for (unsigned i = 0; i < owner->count; ++i) {
        const rl_ps_draw_witness *w = &owner->ranges[i];
        rl_orbis_direct_run run;
        const char *reason = ps_draw_run_locked(w->range, &run);
        if (reason)
            return reason;
        if (w->lifetime != run.lifetime || w->view != run.view || w->offset != run.offset)
            return "PS owner mapping changed";
        if (!rl_versions_match_locked(run.addr, run.size, w->token))
            return "PS owner version changed";
    }
    return NULL;
}

static bool ps_inverse_locked(uint64_t addr, size_t bytes, rl_orbis_direct_run *run)
{
    return ps_interval_locked(addr, bytes, RL_ORBIS_PROT_GPU_READ, run);
}

uint64_t rl_ps_read_record_locked(uint64_t addr, size_t bytes)
{
    rl_orbis_direct_run run;
    return ps_inverse_locked(addr, bytes, &run) ? rl_versions_record_locked(addr, bytes, &run, 1) : 0;
}

bool rl_ps_read_match_locked(uint64_t addr, size_t bytes, uint64_t version)
{
    rl_orbis_direct_run run;
    return version && ps_inverse_locked(addr, bytes, &run) && rl_versions_match_locked(addr, bytes, version);
}

uint64_t rl_orbis_texture_version(uint64_t addr, size_t bytes, uint64_t previous)
{
#if defined(__linux__)
    if (!rl_ps_versions_lock())
        return 0;
    rl_orbis_ps_read_span span;
    rl_orbis_direct_run run;
    uint64_t version = 0;
    /** @brief Same inverse proof as PS reads, without the scalar request size
     * limit. Only elide memcpy; a read through pread could independently fail. */
    if (ps_span_locked(addr, bytes, &span, false) == RL_DIRECT_OK &&
        ps_run_locked(addr, bytes, RL_ORBIS_PROT_GPU_READ, span, &run) && direct_view_at(addr)->alloc->delta_view)
        version = rl_versions_match_locked(addr, bytes, previous) ? previous : rl_versions_record_locked(addr, bytes, &run, 1);
    rl_ps_versions_unlock();
    return version;
#else
    (void)addr;
    (void)bytes;
    (void)previous;
    return 0;
#endif
}

uint64_t rl_orbis_before_copy(uint64_t addr, size_t bytes)
{
    if (!bytes || bytes > UINT64_MAX - addr)
        return 0;
    pthread_mutex_lock(&g_lock);
    uint64_t version = 0;
    if (g_vm.host_page && g_ps5_space && versions_available_locked()) {
        rl_fragment_region *rows = malloc(RL_FRAG_LIMIT * sizeof *rows);
        rl_fragment_projection *pages = malloc(sizeof *pages);
        rl_fragment_span planes[2] = { { addr, bytes }, { 0, 0 } };
        size_t n = 0;
        if (rows && pages && range_facts_locked(planes, rows, RL_FRAG_LIMIT, &n) == RL_FRAG_OK &&
            rl_fragment_project(pages, planes, rows, n, g_versions_map, true) == RL_FRAG_OK &&
            pages->epoch && !pages->count[1] && g_versions_map == __atomic_load_n(&g_vm.map_gen, __ATOMIC_ACQUIRE))
            version = rl_versions_record_locked(addr, bytes, pages->inverse[0], pages->count[0]);
        free(pages);
        free(rows);
    }
    pthread_mutex_unlock(&g_lock);
    return version;
}

bool rl_orbis_unchanged(uint64_t addr, size_t bytes, uint64_t version)
{
    pthread_mutex_lock(&g_lock);
    bool current = versions_available_locked() && rl_versions_match_locked(addr, bytes, version);
    pthread_mutex_unlock(&g_lock);
    return current;
}

const char *rl_orbis_version_publish(uint64_t *version, uint64_t addr, const uint8_t *before,
                                     const uint8_t *after, size_t bytes)
{
    pthread_mutex_lock(&g_lock);
    if (g_pin.token || !versions_available_locked())
        *version = 0;
    const char *reason = rl_versions_publish_locked(version, addr, before, after, bytes);
    pthread_mutex_unlock(&g_lock);
    return reason;
}

uint64_t rl_orbis_fragment_arm(const rl_orbis_color *color)
{
    bool clear = fragment_modes_clear();
    pthread_mutex_lock(&g_lock);
    g_fragment_generation = 0;
    if (clear && color && fragment_available_locked() && g_fragment_serial < UINT64_MAX - 1) {
        uint64_t serial = ++g_fragment_serial;
        if (!g_fragment)
            g_fragment = calloc(1, sizeof *g_fragment);
        if (g_fragment && !rl_fragment_lookup_vm(g_fragment, color, g_fragment->value.epoch)) {
            rl_fragment_region *rows = malloc(RL_FRAG_LIMIT * sizeof *rows);
            size_t n;
            if (!rows || rl_orbis_fragment_facts_locked(color, rows, RL_FRAG_LIMIT, &n) != RL_FRAG_OK ||
                rl_fragment_rebuild_vm(g_fragment, color, rows, n, serial, true) != RL_FRAG_OK)
                fragment_drop_locked();
            free(rows);
        }
        if (g_fragment && fragment_available_locked() && fragment_guards_clear_locked())
            g_fragment_generation = serial;
    }
    if (!g_fragment_generation && g_fragment)
        fragment_drop_locked();
    uint64_t generation = g_fragment_generation;
    pthread_mutex_unlock(&g_lock);
    return generation;
}

#ifdef RL_ORBIS_COPY_READS
static bool fragment_current(const rl_orbis_color *color, uint64_t generation, bool quiet)
#else
bool rl_orbis_fragment_current(const rl_orbis_color *color, uint64_t generation)
#endif
{
    bool clear = fragment_modes_clear();
    pthread_mutex_lock(&g_lock);
    if (g_fragment && (!clear || !fragment_available_locked() || !fragment_guards_clear_locked()))
        fragment_drop_locked();
    bool current = generation && generation == g_fragment_generation && color &&
                   rl_fragment_lookup_vm(g_fragment, color, g_fragment->value.epoch);
#ifdef RL_ORBIS_COPY_READS
    if (quiet && generation == g_fragment_read)
        current = false;
#endif
    pthread_mutex_unlock(&g_lock);
    return current;
}

#ifdef RL_ORBIS_COPY_READS
bool rl_orbis_fragment_current(const rl_orbis_color *color, uint64_t generation)
{
    return fragment_current(color, generation, false);
}

bool rl_orbis_fragment_read_quiet(const rl_orbis_color *color, uint64_t generation)
{
    return fragment_current(color, generation, true);
}
#endif

bool rl_orbis_image_gpu_access(uint64_t addr, size_t size, uint32_t need)
{
    pthread_mutex_lock(&g_lock);
    bool allowed = image_gpu_access_locked(addr, size, need);
    pthread_mutex_unlock(&g_lock);
    return allowed;
}

static bool direct_gpu_copy(direct_alloc *a, uint64_t offset, uint8_t *dst, const uint8_t *src, size_t n)
{
    if (offset > a->size || n > a->size - offset)
        return false;
#if defined(__linux__)
    if (a->amm_owned) {
        uint8_t *view = direct_delta_view(a);
        if (!view)
            return false;
        if (src)
            memcpy(view + offset, src, n);
        else
            memcpy(dst, view + offset, n);
        return true;
    }
    if (dst && a->delta_view) {
        memcpy(dst, a->delta_view + offset, n);
        return true;
    }
    if (src)
        a->mapped = true;
    size_t done = 0;
    while (done < n) {
        off_t pos = (off_t)(a->backing_offset + offset + done);
        ssize_t amount = src ? pwrite(g_direct_backing.fd, src + done, n - done, pos)
                             : pread(g_direct_backing.fd, dst + done, n - done, pos);
        if (amount < 0 && errno == EINTR)
            continue;
        if (amount <= 0)
            return false;
        done += (size_t)amount;
    }
#else
    if (src)
        memcpy(a->backing.host + offset, src, n);
    else
        memcpy(dst, a->backing.host + offset, n);
#endif
    return true;
}

static uint64_t ps_serial;
static _Thread_local uint64_t ps_epoch;

static const char *ps_output_locked(uint64_t addr, size_t bytes, rl_orbis_direct_run *run, uint8_t **guest)
{
    uint32_t rights = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    if (!ps_interval_locked(addr, bytes, rights, run))
        return "PS retry color target";
#if defined(__linux__)
    uint8_t *view = direct_delta_view(direct_view_at(addr)->alloc);
    if (!view)
        return "PS retry color mapping";
    *guest = view + run->offset;
    return NULL;
#else
    (void)guest;
    return "PS retry color mapping";
#endif
}

#include "ps_spans_impl.h"
#include "pix1_sink_impl.h"
#include "compute_image_publish.inc"
#include "fast_store_owner_impl.h"
#include "rdna_memory.inc"

static const char *ps_color_locked(const rl_ps_refill *r, rl_orbis_direct_run *run, uint8_t **guest)
{
    if (r->target_bytes != sizeof r->pixels)
        return "PS retry color target";
    return ps_output_locked(r->target, sizeof r->pixels, run, guest);
}

typedef struct ps_image {
    rl_orbis_color color;
    size_t bytes, tight;
    uint64_t lifetime, offset, token;
    uint8_t *original, *pixels, *packed;
} ps_image;

typedef struct ps_images {
    unsigned count;
    ps_image image[8];
    uint8_t data[];
} ps_images;

static _Thread_local ps_images *ps_targets;

static bool ps_overlaps(uint64_t lifetime, uint64_t offset, size_t bytes, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        const ps_image *p = &ps_targets->image[i];
        if (p->lifetime == lifetime && p->offset < offset + bytes && offset < p->offset + p->bytes)
            return true;
    }
    return false;
}

static const char *ps_images_locked(bool open, uint8_t **output)
{
    for (unsigned i = 0; i < ps_targets->count; ++i) {
        ps_image *p = &ps_targets->image[i];
        uint64_t addr = p->color.image.address;
        rl_orbis_direct_run run;
        const char *reason = ps_output_locked(addr, p->bytes, &run, &output[i]);
        if (reason)
            return reason;
        if (ps_overlaps(run.lifetime, run.offset, p->bytes, i))
            return "PS retry target overlap";
        if (open) {
            p->lifetime = run.lifetime;
            p->offset = run.offset;
            p->token = rl_versions_record_locked(addr, p->bytes, &run, 1);
            if (!p->token)
                return "PS retry writers";
        } else if (run.lifetime != p->lifetime || run.offset != p->offset ||
                   !rl_versions_match_locked(addr, p->bytes, p->token)) {
            return "PS retry version changed";
        }
    }
    return NULL;
}

static void ps_capture_locked(uint8_t **output)
{
    for (unsigned i = 0; i < ps_targets->count; ++i) {
        ps_image *p = &ps_targets->image[i];
        memcpy(p->original, output[i], p->bytes);
    }
}

static const char *ps_convert(bool pack)
{
    for (unsigned i = 0; i < ps_targets->count; ++i) {
        ps_image *p = &ps_targets->image[i];
        rl_orbis_color_status status = pack ?
            rl_orbis_color_pack(&p->color, p->original, p->bytes, p->pixels, p->tight, p->packed, p->bytes) :
            rl_orbis_color_unpack(&p->color, p->original, p->bytes, p->pixels, p->tight);
        if (status != RL_COLOR_OK)
            return "PS retry color conversion";
    }
    return NULL;
}

static const char *ps_open_locked(rl_ps_refill *r)
{
    uint64_t target = r->target, bytes = r->target_bytes;
    const direct_view *v = direct_view_at(target);
    if (!bytes || !v || !v->gpu_only || v->alloc->amm_owned || !v->alloc->lifetime ||
        bytes > v->span.end - target || v->offset > v->alloc->size || v->size > v->alloc->size - v->offset)
        return "PS retry target";
    if (g_pixel_topology == UINT64_MAX)
        return "PS retry writers";
    if (ps_serial == UINT64_MAX)
        return "PS retry epoch exhausted";
    if (ps_targets) {
        uint8_t *output[8];
        const char *reason = ps_images_locked(true, output);
        if (reason)
            return reason;
        if (r->epoch)
            ps_capture_locked(output);
    } else if (r->color) {
        rl_orbis_direct_run run;
        uint8_t *guest;
        const char *reason = ps_color_locked(r, &run, &guest);
        if (reason)
            return reason;
        r->target_token = rl_versions_record_locked(target, sizeof r->original, &run, 1);
        if (!r->target_token)
            return "PS retry writers";
        memcpy(r->original, guest, sizeof r->original);
        memcpy(r->pixels, r->original, sizeof r->pixels);
    }
    r->epoch = ps_epoch = ++ps_serial;
    r->target_lifetime = v->alloc->lifetime;
    r->target_offset = v->offset + (target - v->addr);
    r->topology = g_pixel_topology;
    r->map = g_versions_map;
    return NULL;
}

static const char *ps_start(rl_ps_refill *r, rl_ps_ownership ownership, const rl_ps_site *sites,
                            unsigned count, uint64_t target, uint64_t bytes, bool color)
{
    if (ownership != RL_PS_ISOLATED_FIXTURE)
        return "PS retry writers";
    if (!r || !sites || !count || count > RL_PS_SITE_LIMIT)
        return "PS retry sites";
    if (ps_epoch)
        return "PS retry nested";
    if (!rl_ps_versions_lock())
        return "PS retry writers";
    *r = (rl_ps_refill){ .target = target, .target_bytes = bytes, .site_count = count, .color = color };
    memcpy(r->sites, sites, count * sizeof *sites);
    const char *reason = ps_open_locked(r);
    rl_ps_versions_unlock();
    return reason;
}

const char *rl_ps_refill_begin(rl_ps_refill *r, rl_ps_ownership ownership, const rl_ps_site *sites,
                              unsigned count, uint64_t target, uint64_t bytes)
{
    return ps_start(r, ownership, sites, count, target, bytes, false);
}

const char *rl_ps_refill_color(rl_ps_refill *r, rl_ps_ownership ownership, const rl_ps_site *sites,
                              unsigned count, uint64_t target, uint64_t bytes)
{
    return ps_start(r, ownership, sites, count, target, bytes, true);
}

static const char *ps_layout(const rl_ps_colors *set, rl_orbis_color_sizes *sizes)
{
    if (!set || !set->count || set->count > 8)
        return "PS retry target count";
    if (set->depth)
        return "PS retry depth";
    uint32_t formats = set->format, masks = set->shader_mask;
    for (unsigned i = 0; i < set->count; ++i) {
        const rl_orbis_color *c = &set->colors[i];
        unsigned channels = c->format == RL_ORBIS_R8 || c->format == RL_ORBIS_R32F ? 1 :
                            c->format == RL_ORBIS_RG8 || c->format == RL_ORBIS_RG16F ? 3 : 15;
        unsigned spi = formats & 15;
        bool exported = (spi == 1 && channels == 1) || (spi == 4 && (channels == 3 || channels == 15)) ||
                        (spi == 9 && channels == 15);
        if (!exported || (masks & 15) != channels)
            return "PS retry color format";
        if (c->write_mask & ~channels)
            return "PS retry color mask";
        formats >>= 4;
        masks >>= 4;
    }
    if (formats || masks)
        return "PS retry color format";
    switch (rl_orbis_color_set_size(set->colors, set->count, sizes)) {
    case RL_COLOR_OK: return NULL;
    case RL_COLOR_BLEND: return "PS retry blend";
    case RL_COLOR_FORMAT:
    case RL_COLOR_PACKED: return "PS retry color format";
    case RL_COLOR_TILED: return "PS retry tiled";
    case RL_COLOR_COMPRESSION: return "PS retry compression";
    case RL_COLOR_LAYERS: return "PS retry layers";
    default: return "PS retry color layout";
    }
}

const char *rl_ps_refill_targets(rl_ps_refill *r, rl_ps_ownership ownership, const rl_ps_site *sites,
                                 unsigned count, const rl_ps_colors *set)
{
    if (ownership != RL_PS_ISOLATED_FIXTURE)
        return "PS retry writers";
    if (ps_epoch)
        return "PS retry nested";
    rl_orbis_color_sizes sizes;
    const char *reason = ps_layout(set, &sizes);
    if (reason)
        return reason;
    if (sizes.total > SIZE_MAX - sizeof *ps_targets)
        return "PS retry color storage";
    ps_targets = malloc(sizeof *ps_targets + sizes.total);
    if (!ps_targets)
        return "PS retry color storage";
    ps_targets->count = set->count;
    uint8_t *data = ps_targets->data;
    for (unsigned i = 0; i < set->count; ++i) {
        const rl_orbis_color *c = &set->colors[i];
        if (rl_orbis_color_set_size(c, 1, &sizes) != RL_COLOR_OK) {
            rl_ps_refill_end();
            return "PS retry color layout";
        }
        ps_targets->image[i] = (ps_image){ .color = *c, .bytes = sizes.padded, .tight = sizes.tight,
            .original = data, .pixels = data + sizes.padded, .packed = data + sizes.padded + sizes.tight };
        data += sizes.total;
    }
    reason = ps_start(r, ownership, sites, count, set->colors[0].image.address, ps_targets->image[0].bytes, false);
    if (reason)
        rl_ps_refill_end();
    return reason;
}

uint8_t *rl_ps_refill_pixels(const rl_ps_refill *r, unsigned slot)
{
    if (!ps_targets || !r || r->epoch != ps_epoch || !r->repeats || r->complete || r->stop || slot >= ps_targets->count)
        return NULL;
    return ps_targets->image[slot].pixels;
}

void rl_ps_refill_end(void)
{
    free(ps_targets);
    ps_targets = NULL;
    ps_epoch = 0;
}

static bool ps_current_locked(const rl_ps_refill *r, uint8_t **output)
{
    if (r->topology != g_pixel_topology || r->map != __atomic_load_n(&g_vm.map_gen, __ATOMIC_ACQUIRE))
        return false;
    for (unsigned i = 0; i < r->count; ++i) {
        const rl_ps_entry *entry = &r->entries[i];
        if (!rl_ps_read_match_locked(entry->va, entry->span.bytes, entry->token))
            return false;
    }
    if (ps_targets) {
        uint8_t *scratch[8];
        return !ps_images_locked(false, output ? output : scratch);
    }
    if (r->color) {
        rl_orbis_direct_run run;
        uint8_t *guest;
        if (ps_color_locked(r, &run, &guest) || run.lifetime != r->target_lifetime ||
            run.offset != r->target_offset || !rl_versions_match_locked(r->target, sizeof r->pixels, r->target_token))
            return false;
        if (output)
            *output = guest;
    }
    return true;
}

static const uint32_t *ps_payload(const rl_ps_refill *r, unsigned site, rl_ps_source src, unsigned words)
{
    if (!src.producer || src.producer > site)
        return NULL;
    for (unsigned i = 0; i < r->count; ++i) {
        const rl_ps_entry *entry = &r->entries[i];
        if (entry->site + 1 == src.producer && src.word + words <= entry->span.bytes / 4)
            return entry->data + src.word;
    }
    return NULL;
}

static const char *ps_checked_address(const rl_ps_site *s, const rl_ps_request *q, unsigned bytes,
                                      uint64_t base, uint32_t extent, uint32_t delta, uint64_t *va)
{
    const uint64_t limit = UINT64_C(1) << 48;
    if (s->buffer) {
        if ((base >> 48) > 1)
            return "PS read buffer controls";
        base &= limit - 1;
    }
    if (s->offset >= (1u << 20) || ((s->offset | delta) & 3) || delta > INT32_MAX - s->offset)
        return "PS read offset";
    uint32_t offset = s->offset + delta;
    if (q->offset != offset)
        return "PS retry source mismatch";
    if (!base || base >= limit || offset >= limit - base || bytes > limit - base - offset)
        return "PS read wrap";
    if (offset > extent || bytes > extent - offset)
        return "PS read bounds";
    *va = base + offset;
    if (*va != (((uint64_t)q->hi << 32) | q->lo) || (*va & 3))
        return "PS retry address";
    return NULL;
}

static const char *ps_resolve(const rl_ps_refill *r, const rl_ps_request *q, unsigned bytes, uint64_t *va)
{
    const rl_ps_site *s = &r->sites[q->site];
    uint64_t base = s->base;
    uint32_t extent = s->extent, delta = s->launch_delta;
    if (s->source.producer) {
        const uint32_t *p = ps_payload(r, q->site, s->source, s->buffer ? 4 : 2);
        if (!p)
            return "PS retry dependency";
        base = ((uint64_t)p[1] << 32) | p[0];
        if (s->buffer)
            extent = p[2];
    }
    if (s->delta.producer) {
        const uint32_t *p = ps_payload(r, q->site, s->delta, 1);
        if (!p)
            return "PS retry dependency";
        delta = *p;
    }
    return ps_checked_address(s, q, bytes, base, extent, delta, va);
}

static const char *ps_checked_span_locked(uint64_t va, unsigned bytes, rl_orbis_ps_read_span *span)
{
    rl_orbis_direct_result status = rl_orbis_ps_read_span_locked(va, bytes, span);
    if (status == RL_DIRECT_UNMAPPED)
        return "PS read unmapped";
    if (status == RL_DIRECT_RIGHTS)
        return "PS read denied";
    if (status != RL_DIRECT_OK)
        return "PS read unsupported view";
    return NULL;
}

static const char *ps_checked_copy_locked(uint64_t va, unsigned bytes, const rl_orbis_ps_read_span *span,
                                          uint64_t *token, uint32_t *data)
{
    for (uint64_t at = va; at < va + bytes;) {
        rl_vm_block b = rl_vm_query(&g_vm, at);
        if ((b.tag >> FLEX_PROT_SHIFT) != RL_ORBIS_PROT_GPU_READ)
            return "PS retry writers";
        at = b.addr + b.size;
    }
    *token = rl_ps_read_record_locked(va, bytes);
    if (!*token)
        return "PS retry writers";
    if (!direct_gpu_copy(direct_view_at(va)->alloc, span->offset, (uint8_t *)data, NULL, bytes))
        return "PS read copy failed";
    return NULL;
}

#include "ps_answer_impl.h"
#ifdef RL_ORBIS_TEST_PIX1_INPUTSET
#include "pix1_inputset_impl.h"
#endif

static const char *ps_copy_locked(rl_ps_refill *r, const rl_ps_request *q)
{
    if (q->site >= r->site_count)
        return "PS retry site";
    const rl_ps_site *s = &r->sites[q->site];
    if (q->root != s->root || q->version != s->version)
        return "PS retry source mismatch";
    if (q->words != s->words || !s->words || s->words > RL_PS_WORD_LIMIT || (s->words & (s->words - 1)))
        return "PS retry count";
    unsigned bytes = s->words * 4;
    uint64_t va;
    const char *reason = ps_resolve(r, q, bytes, &va);
    if (reason)
        return reason;
    if (r->repeats >= RL_PS_REPEATS || r->count >= RL_PS_REPEATS ||
        bytes > RL_PS_REPEATS * RL_PS_WORD_LIMIT * 4 - r->bytes)
        return "PS retry limit 32";
    for (unsigned i = 0; i < r->count; ++i)
        if (r->entries[i].site == q->site)
            return "PS retry no progress";

    rl_ps_entry entry = { .site = q->site, .va = va };
    rl_orbis_ps_read_span *span = &entry.span;
    reason = ps_checked_span_locked(va, bytes, span);
    if (reason)
        return reason;
    if (ps_targets ? ps_overlaps(span->lifetime, span->offset, bytes, ps_targets->count) :
        (span->lifetime == r->target_lifetime && span->offset < r->target_offset + r->target_bytes &&
         r->target_offset < span->offset + bytes))
        return "PS read target alias";
    reason = ps_checked_copy_locked(va, bytes, span, &entry.token, entry.data);
    if (reason)
        return reason;
    r->entries[r->count++] = entry;
    r->bytes += bytes;
    return NULL;
}

static const char *ps_restart_locked(rl_ps_refill *r)
{
    memset(r->entries, 0, sizeof r->entries);
    memset(r->original, 0, sizeof r->original);
    memset(r->pixels, 0, sizeof r->pixels);
    r->target_token = 0;
    r->complete = false;
    r->count = r->bytes = 0;
    if (r->restarted)
        return "PS retry version changed";
    if (r->repeats >= RL_PS_REPEATS)
        return "PS retry limit 32";
    if (!versions_available_locked())
        return "PS retry writers";
    const char *reason = ps_open_locked(r);
    if (!reason)
        r->restarted = true;
    return reason;
}

static bool ps_lock(rl_ps_refill *r)
{
    bool valid = !r->color || r->target_token;
    for (unsigned i = 0; i < r->count; ++i)
        if (!r->entries[i].token)
            valid = false;
    if (valid && rl_ps_versions_lock())
        return true;
    r->stop = "PS retry writers";
    return false;
}

rl_ps_action rl_ps_refill_commit(rl_ps_refill *r)
{
    if (r->stop)
        return RL_PS_STOP;
    if (!ps_epoch || ps_epoch != r->epoch)
        r->stop = "PS retry epoch lost";
    else if (!r->color && !ps_targets)
        r->stop = "PS retry color missing";
    else if (ps_targets && !r->repeats)
        r->stop = "PS retry color not repeated";
    else if (!r->complete)
        r->stop = "PS retry incomplete";
    if (r->stop || !ps_lock(r))
        return RL_PS_STOP;
    uint8_t *guest[8];
    bool current = ps_current_locked(r, guest);
    if (current && ps_targets) {
        for (unsigned i = 0; i < ps_targets->count; ++i) {
            const ps_image *p = &ps_targets->image[i];
            write_backstop_locked(p->color.image.address, p->bytes);
            memcpy(guest[i], p->packed, p->bytes);
        }
    } else if (current) {
        write_backstop_locked(r->target, sizeof r->pixels);
        memcpy(guest[0], r->pixels, sizeof r->pixels);
    } else {
        r->stop = ps_restart_locked(r);
        if (!r->stop)
            ++r->repeats;
    }
    rl_ps_versions_unlock();
    if (current)
        rl_ps_refill_end();
    else if (!r->stop && ps_targets)
        r->stop = ps_convert(false);
    return r->stop ? RL_PS_STOP : current ? RL_PS_COMMITTED : RL_PS_RESTART;
}

rl_ps_action rl_ps_refill_step(rl_ps_refill *r, const rl_ps_request *q, const uint32_t *terminal)
{
    static const rl_ps_request empty;
    if (r->stop)
        return RL_PS_STOP;
    if (!ps_epoch || ps_epoch != r->epoch)
        r->stop = "PS retry epoch lost";
    else if (r->complete)
        r->stop = "PS retry finished";
    else if (!terminal)
        r->stop = "PS retry missing terminal";
    else if (*terminal)
        r->stop = "PS read shader fault";
    else if (!q)
        r->stop = "PS retry missing request";
    else if (memcmp(q, &empty, sizeof empty) && q->claimed != 1)
        r->stop = "PS retry malformed";
    else if (q->claimed && ((((uint64_t)q->epoch_hi << 32) | q->epoch_lo) != r->epoch || q->attempt != r->count))
        r->stop = "PS retry stale";
    else if (q->claimed && q->kind != RL_PS_NEED_BYTES)
        r->stop = q->kind == RL_PS_NEED_DESCRIPTOR ? "PS retry descriptor unsupported" : "PS retry kind";
    if (r->stop)
        return RL_PS_STOP;
    if (!ps_lock(r))
        return RL_PS_STOP;
    bool changed = !ps_current_locked(r, NULL);
    if (!changed && q->claimed) {
        r->stop = ps_copy_locked(r, q);
        uint8_t *output[8];
        changed = !r->stop && !ps_current_locked(r, output);
        if (!changed && !r->stop && ps_targets && !r->repeats)
            ps_capture_locked(output);
        if (!changed && !r->stop && r->color)
            memcpy(r->pixels, r->original, sizeof r->pixels);
    }
    if (changed)
        r->stop = ps_restart_locked(r);
    rl_ps_versions_unlock();
    if (r->stop)
        return RL_PS_STOP;
    if (ps_targets && (changed || q->claimed || r->repeats)) {
        r->stop = ps_convert(!changed && !q->claimed);
        if (r->stop)
            return RL_PS_STOP;
    }
    if (!changed && !q->claimed) {
        r->complete = true;
        return RL_PS_COMPLETE;
    }
    ++r->repeats;
    return changed ? RL_PS_RESTART : RL_PS_REPEAT;
}

#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
/** @brief Read each mapped lane once. The private equal prefix and captured
 * mismatch reconstruct the tile without going back to a live alias. */
static bool equal_mapped_tile(const uint8_t *mapped, const uint8_t *saved, uint8_t *dst)
{
    const volatile __m128i_u *live = (const volatile __m128i_u *)mapped;
    for (size_t i = 0; i < 65536; i += 64) {
        __m128i a = live[i / 16];
        __m128i b = live[i / 16 + 1];
        __m128i c = live[i / 16 + 2];
        __m128i d = live[i / 16 + 3];
        const __m128i_u *old = (const __m128i_u *)(saved + i);
        __m128i lo = _mm_and_si128(_mm_cmpeq_epi8(a, old[0]), _mm_cmpeq_epi8(b, old[1]));
        __m128i hi = _mm_and_si128(_mm_cmpeq_epi8(c, old[2]), _mm_cmpeq_epi8(d, old[3]));
        if (_mm_movemask_epi8(_mm_and_si128(lo, hi)) == 0xffff)
            continue;
        memcpy(dst, saved, i);
        memcpy(dst + i, &a, 16);
        memcpy(dst + i + 16, &b, 16);
        memcpy(dst + i + 32, &c, 16);
        memcpy(dst + i + 48, &d, 16);
        for (size_t j = i + 64; j < 65536; j += 16) {
            __m128i word = live[j / 16];
            memcpy(dst + j, &word, 16);
        }
        return false;
    }
    return true;
}
#endif

static bool gpu_transfer_locked(uint64_t addr, size_t n, uint32_t perm, uint8_t *dst, const uint8_t *src,
                                const uint8_t *saved, bool *equal)
{
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    if (dst)
        external_event(&external_reads);
#endif
#ifdef RL_ORBIS_COPY_READS
    if (dst)
        fragment_touch_locked(addr, n, false);
#endif
    if (!perm || (perm & ~RL_VM_RW))
        return false;
    uint32_t need = 0;
    if (perm & RL_VM_R)
        need |= RL_ORBIS_PROT_GPU_READ;
    if (perm & RL_VM_W)
        need |= RL_ORBIS_PROT_GPU_WRITE;
    if (!rl_orbis_mapped(addr, n) || !image_gpu_access_locked(addr, n, need))
        return false;
    for (size_t done = 0; done < n;) {
        uint64_t at = addr + done;
        rl_vm_block b = rl_vm_query(&g_vm, at);
        size_t bytes = n - done;
        if (bytes > b.size - (at - b.addr))
            bytes = b.size - (at - b.addr);
        if (!bytes)
            return false;
        if (gpu_direct_block(&b)) {
            direct_view *v = direct_view_at(at);
            if (!v || ((b.tag >> FLEX_PROT_SHIFT) & need) != need)
                return false;
            uint64_t inside = at - v->addr;
            if (bytes > v->size - inside)
                bytes = v->size - inside;
#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
            if (saved && bytes == n && !v->alloc->amm_owned && v->alloc->delta_view) {
                uint64_t offset = v->offset + inside;
                if (offset > v->alloc->size || n > v->alloc->size - offset)
                    return false;
                *equal = equal_mapped_tile(v->alloc->delta_view + offset, saved, dst);
                return true;
            }
#else
            (void)saved;
            (void)equal;
#endif
            if ((src || dst) && !direct_gpu_copy(v->alloc, v->offset + inside,
                    dst ? dst + done : NULL, src ? src + done : NULL, bytes))
                return false;
        } else if ((b.perm & perm) != perm || ((b.tag & FLEX_TAG_MASK) == DIRECT_TAG && (b.tag & GPU_ONLY_VIEW)) ||
                   (dst && rl_vm_kernel_read_checked(&g_vm, dst + done, at, bytes)) ||
                   (src && rl_vm_kernel_write_checked(&g_vm, at, src + done, bytes))) {
            return false;
        }
        done += bytes;
    }
    return true;
}

static bool gpu_span_locked(uint64_t addr, size_t n, uint32_t perm, uint8_t *dst, const uint8_t *src)
{
    return gpu_transfer_locked(addr, n, perm, dst, src, NULL, NULL);
}

#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
bool rl_orbis_agc_read_tile(uint64_t addr, uint8_t *dst, const uint8_t *saved, bool *equal)
{
    *equal = false;
    pthread_mutex_lock(&g_lock);
    rl_shadow_access(SH_BACKSTOP, addr, 65536, false);
    bool ok = gpu_transfer_locked(addr, 65536, RL_VM_R, dst, NULL, saved, equal);
    pthread_mutex_unlock(&g_lock);
    return ok;
}
#endif

bool rl_orbis_agc_accessible(uint64_t addr, size_t n, uint32_t perm)
{
    pthread_mutex_lock(&g_lock);
    bool ok = gpu_span_locked(addr, n, perm, NULL, NULL);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

int rl_orbis_prt_gpu(uint64_t addr, size_t size, void *dst, const void *src)
{
    if (!size || addr < RL_AMM_START || addr >= RL_AMM_END || !!dst == !!src)
        return -1;
    pthread_mutex_lock(&g_lock);
    const direct_view *v = direct_view_at(addr);
    const rl_vm_block b = rl_vm_query(&g_vm, addr);
    const uint32_t need = src ? RL_ORBIS_PROT_GPU_WRITE : RL_ORBIS_PROT_GPU_READ;
    int result = -1;
    if (v && v->alloc->amm_owned) {
        result = ((b.tag >> FLEX_PROT_SHIFT) & need) && size <= v->span.end - addr && size <= b.size - (addr - b.addr);
        if (result && src)
            rl_fast_writer_notice(addr, size, "history PRT write");
        if (result)
            result = direct_gpu_copy(v->alloc, v->offset + addr - v->addr, dst, src, size);
    }
    pthread_mutex_unlock(&g_lock);
    return result;
}

bool rl_orbis_queue_label(uint64_t addr, void *dst, const void *src, size_t n)
{
    rl_shadow_access(SH_LABEL, addr, n, src != NULL);
    if (!!dst == !!src || (n != 4 && n != 8) || (addr & (n - 1)) || !addr || addr > UINT64_MAX - n)
        return false;
    pthread_mutex_lock(&g_lock);

    if (src)
        fragment_write_locked(addr, n);
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    else
        external_event(&external_reads);
#endif
#ifdef RL_ORBIS_COPY_READS
    if (!src)
        g_fragment_read = g_fragment_generation;
#endif
    uint32_t need = src ? RL_ORBIS_PROT_GPU_WRITE : RL_ORBIS_PROT_GPU_READ;
    direct_view *v = direct_view_at(addr);
    bool ok = (!v || (!v->gpu_only && !v->alloc->amm_owned)) && image_gpu_access_locked(addr, n, need) &&
              rl_orbis_guest_accessible(addr, n, src ? RL_VM_W : RL_VM_R);
    if (ok) {
        void *word = g_vm.base + addr;
        uint64_t value = 0;
        if (src) {
            memcpy(&value, src, n);
            if (n == 4)
                __atomic_store_n((uint32_t *)word, (uint32_t)value, __ATOMIC_RELEASE);
            else
                __atomic_store_n((uint64_t *)word, value, __ATOMIC_RELEASE);
            rl_dirty_mark_vm(&g_vm, addr, n);
        } else {
            value = n == 4 ? __atomic_load_n((uint32_t *)word, __ATOMIC_ACQUIRE) : __atomic_load_n((uint64_t *)word, __ATOMIC_ACQUIRE);
            memcpy(dst, &value, n);
        }
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

bool rl_orbis_agc_read(uint64_t addr, void *dst, size_t n)
{
    pthread_mutex_lock(&g_lock);
    bool ok = rl_orbis_compute_view_read_locked(addr, dst, n);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

static const char *pixel_preflight_locked(const rl_pixel_output *out, unsigned count)
{
    if (!out || !count || count > 2)
        return "pixel atomic output count";
    if (!g_ps5_space || g_pixel_topology == UINT64_MAX || g_pin.token || g_pin_waiters ||
        __atomic_load_n(&g_vm.release_hook, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_vm.host_import_hook, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_vm.change_hook, __ATOMIC_ACQUIRE))
        return "pixel atomic unstable VM";
    const uint32_t gpu = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    for (unsigned i = 0; i < count; ++i) {
        const rl_pixel_output *o = out + i;
        if (!o->width || !o->height || o->width > o->pitch / 4 || ((o->pitch | o->addr) & 3) ||
            o->pitch > SIZE_MAX / o->height || !o->before || !o->after || o->before == o->after)
            return "pixel atomic invalid span";
        size_t bytes = o->pitch * o->height;
        if (!o->addr || o->addr >= g_vm.size || bytes > g_vm.size - o->addr)
            return "pixel atomic outside VM";
        if (i && o->addr < out[0].addr + out[0].pitch * out[0].height && out[0].addr < o->addr + bytes)
            return "pixel atomic physical alias";
        const direct_view *v = direct_view_at(o->addr);
        rl_vm_block b;
        if (!v || v->gpu_only || v->alloc->amm_owned || !v->alloc->lifetime || bytes > v->span.end - o->addr ||
            !rl_vm_uniform(&g_vm, o->addr, bytes, &b) || (b.tag & FLEX_TAG_MASK) != DIRECT_TAG ||
            (b.tag & GPU_ONLY_VIEW) || b.perm != RL_VM_RW || ((b.tag >> FLEX_PROT_SHIFT) & gpu) != gpu ||
            !image_gpu_access_locked(o->addr, bytes, gpu))
            return "pixel atomic needs direct CPU and GPU read/write";
        uint64_t mask = g_vm.host_page - 1, start = o->addr & ~mask;
        uint64_t span = ((o->addr + bytes + mask) & ~mask) - start;
        if (b.linked_exec || rl_cw_host_masked(&g_vm, start, span) ||
            rl_cw_host_code_guarded(&g_vm, start, span) || rl_orbis_video_observed_locked(o->addr, bytes))
            return "pixel atomic observed output";
        if (v->alloc->live_views > 1) {
            uint64_t first = v->offset + (o->addr - v->addr);
            for (const direct_view *x = g_direct_views; x; x = x->next)
                if (x != v && x->alloc == v->alloc && x->offset < first + bytes && first < x->offset + x->size)
                    return "pixel atomic physical alias";
        }
    }
    return NULL;
}

static bool pixel_snapshot_locked(const rl_pixel_output *o, bool compare)
{
    const uint8_t *guest = rl_vm_host(&g_vm, o->addr);
    if (!compare)
        rl_shadow_access(SH_STORE, o->addr, o->pitch * o->height, false);
    for (size_t y = 0; y < o->height; ++y) {
        size_t row = y * o->pitch;
        for (size_t x = 0; x < o->width; ++x) {
            size_t off = row + x * 4;
            const uint32_t *src = (const uint32_t *)(guest + off);
            uint32_t value = __atomic_load_n(src, __ATOMIC_ACQUIRE);
            if (!compare)
                memcpy(o->before + off, &value, sizeof value);
            else if (memcmp(o->before + off, &value, sizeof value))
                return false;
        }
        if (!compare)
            memset(o->before + row + o->width * 4, 0, o->pitch - o->width * 4);
    }
    return true;
}

const char *rl_pixel_preload(rl_pixel_vm *vm, const rl_pixel_output *out, unsigned count)
{
    vm->count = 0;
    pthread_mutex_lock(&g_lock);
    rl_cw_guard();
    const char *reason = pixel_preflight_locked(out, count);
    if (!reason) {
        for (unsigned i = 0; i < count; ++i) {
            vm->out[i] = out[i];
            pixel_snapshot_locked(out + i, false);
        }
        vm->generation = g_pixel_topology;
        vm->count = count;
    }
    rl_cw_unguard();
    pthread_mutex_unlock(&g_lock);
    return reason;
}

static void pixel_commit_locked(const rl_pixel_output *o)
{
    uint8_t *guest = rl_vm_host(&g_vm, o->addr);
    write_backstop_locked(o->addr, o->pitch * o->height);
    for (size_t y = 0; y < o->height; ++y) {
        size_t row = y * o->pitch;
        bool changed = false;
        for (size_t x = 0; x < o->width; ++x) {
            size_t off = row + x * 4;
            if (!memcmp(o->before + off, o->after + off, 4))
                continue;
            uint32_t value;
            memcpy(&value, o->after + off, sizeof value);
            __atomic_store_n((uint32_t *)(guest + off), value, __ATOMIC_RELEASE);
            changed = true;
        }
        if (changed)
            rl_dirty_mark_vm(&g_vm, o->addr + row, o->width * 4);
    }
}

const char *rl_pixel_publish(rl_pixel_vm *vm)
{
    unsigned count = vm->count;
    if (!count)
        return "pixel atomic inactive snapshot";
    vm->count = 0;
    pthread_mutex_lock(&g_lock);
    rl_cw_guard();
    const char *reason = vm->generation != g_pixel_topology ? "pixel atomic mapping changed" :
                         pixel_preflight_locked(vm->out, count);
    for (unsigned i = 0; !reason && i < count; ++i)
        if (!pixel_snapshot_locked(vm->out + i, true))
            reason = "pixel atomic contents changed";
    if (!reason && rl_vkdev_lost())
        reason = "pixel atomic device lost";
    if (!reason)
        for (unsigned i = 0; i < count; ++i)
            pixel_commit_locked(vm->out + i);
    rl_cw_unguard();
    pthread_mutex_unlock(&g_lock);
    return reason;
}

static int compare_tile_offset(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static bool distinct_gpu_tiles(uint64_t addr, size_t n)
{
    size_t count = n / 65536;
    uint64_t *offsets = malloc(count * sizeof *offsets);
    if (!offsets)
        return false;
    bool ok = true;
    for (size_t i = 0; i < count; i++) {
        const direct_view *v = direct_view_at(addr + i * 65536);
        if (!v || !v->gpu_only || v->addr != addr + i * 65536 || v->size != 65536) {
            ok = false;
            break;
        }
        offsets[i] = v->alloc->offset + v->offset;
    }
    if (ok) {
        qsort(offsets, count, sizeof *offsets, compare_tile_offset);
        for (size_t i = 1; i < count; i++)
            if (offsets[i] - offsets[i - 1] < 65536)
                ok = false;
    }
    free(offsets);
    return ok;
}

bool rl_orbis_draw_write_lock(uint64_t addr, size_t n)
{
    if (!n || ((addr | n) & 65535) || addr >= g_vm.size || n > g_vm.size - addr)
        return false;
    pthread_mutex_lock(&g_lock);
    rl_vm_block b = rl_vm_query(&g_vm, addr);
    if (b.perm == RL_VM_RW && n <= b.size - (addr - b.addr) &&
        rl_orbis_compute_view_writable_locked(addr, n) && !rl_cw_host_code_guarded(&g_vm, addr, n)) {
        const direct_view *v = direct_view_at(addr);
        if (!v || n <= v->size - (addr - v->addr))
            return true;
    }
    if (b.perm == RL_VM_NONE && direct_view_at(addr) &&
        gpu_span_locked(addr, n, RL_VM_W, NULL, NULL) && distinct_gpu_tiles(addr, n))
        return true;
    pthread_mutex_unlock(&g_lock);
    return false;
}

bool rl_orbis_agc_write(uint64_t addr, const void *src, size_t n)
{
    pthread_mutex_lock(&g_lock);
    bool ok = rl_orbis_compute_view_write_locked(addr, src, n);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

bool rl_orbis_compute_view_readable_locked(uint64_t addr, size_t n)
{
    return gpu_span_locked(addr, n, RL_VM_R, NULL, NULL);
}

bool rl_orbis_compute_view_read_locked(uint64_t addr, void *dst, size_t n)
{
    rl_shadow_access(SH_BACKSTOP, addr, n, false);
    return gpu_span_locked(addr, n, RL_VM_R, dst, NULL);
}

bool rl_orbis_compute_view_writable_locked(uint64_t addr, size_t n)
{
    return gpu_span_locked(addr, n, RL_VM_RW, NULL, NULL);
}

bool rl_orbis_compute_view_write_locked(uint64_t addr, const void *src, size_t n)
{
    write_backstop_locked(addr, n);
    return gpu_span_locked(addr, n, RL_VM_W, NULL, NULL) && gpu_span_locked(addr, n, RL_VM_W, NULL, src);
}

#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
__attribute__((target("avx512bw")))
static void delta_masked(uint8_t *dst, const uint8_t *before, const uint8_t *after, size_t bytes)
{
    for (size_t i = 0; i < bytes; i += 64) {
        __m512i old = _mm512_loadu_si512(before + i);
        __m512i next = _mm512_loadu_si512(after + i);
        _mm512_mask_storeu_epi8(dst + i, _mm512_cmpneq_epi8_mask(old, next), next);
    }
}
#endif

/** @brief Store only changed lanes, leaving independently written guest bytes untouched. */
static void direct_delta_words(uint8_t *dst, const uint8_t *before, const uint8_t *after, size_t bytes)
{
    size_t i = 0;
#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
    if (bytes >= 64 && __builtin_cpu_supports("avx512bw")) {
        i = bytes & ~(size_t)63;
        delta_masked(dst, before, after, i);
    }
    for (; bytes - i >= 16; i += 16) {
        __m128i old = _mm_loadu_si128((const __m128i *)(before + i));
        __m128i next = _mm_loadu_si128((const __m128i *)(after + i));
        unsigned changed = 0xffffu ^ (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(old, next));
        if (changed == 0xffffu) {
            _mm_storeu_si128((__m128i *)(dst + i), next);
        } else if (changed == 0x7777u) {
            for (unsigned j = 0; j < 16; j += 4)
                memcpy(dst + i + j, after + i + j, 3);
        } else if (changed == 0x8888u) {
            for (unsigned j = 3; j < 16; j += 4)
                dst[i + j] = after[i + j];
        } else {
            while (changed) {
                size_t pos = i + (unsigned)__builtin_ctz(changed);
                dst[pos] = after[pos];
                changed &= changed - 1;
            }
        }
    }
#endif
    const uint64_t low = UINT64_C(0x7f7f7f7f7f7f7f7f);
    for (; bytes - i >= 8; i += 8) {
        uint64_t old, next;
        memcpy(&old, before + i, 8);
        memcpy(&next, after + i, 8);
        uint64_t diff = old ^ next;
        if (!diff)
            continue;
        uint64_t changed = (((diff & low) + low) | diff) & ~low;
        if (changed == ~low) {
            memcpy(dst + i, &next, 8);
            continue;
        }
        if (changed == (RL_HOST_BE ? UINT64_C(0x8080800080808000) : UINT64_C(0x0080808000808080))) {
            memcpy(dst + i, after + i, 3);
            memcpy(dst + i + 4, after + i + 4, 3);
            continue;
        }
        while (changed) {
            unsigned lane = (unsigned)__builtin_ctzll(changed) / 8;
            size_t pos = i + (RL_HOST_BE ? 7 - lane : lane);
            dst[pos] = after[pos];
            changed &= changed - 1;
        }
    }
    for (; i < bytes; i++)
        if (before[i] != after[i])
            dst[i] = after[i];
}

static void compute_delta_words(uint8_t *dst, const uint8_t *before, const uint8_t *after, size_t bytes)
{
    for (size_t i = 0; i < bytes;) {
        if (before[i] == after[i]) {
            ++i;
            continue;
        }
        size_t end = i + 1;
        while (end < bytes && before[end] != after[end])
            ++end;
        while (i < end) {
            uintptr_t addr = (uintptr_t)(dst + i);
            if (!(addr & 7) && end - i >= 8) {
                uint64_t v;
                memcpy(&v, after + i, sizeof v);
                __atomic_store_n((uint64_t *)(dst + i), v, __ATOMIC_RELEASE);
                i += sizeof v;
            } else if (!(addr & 3) && end - i >= 4) {
                uint32_t v;
                memcpy(&v, after + i, sizeof v);
                __atomic_store_n((uint32_t *)(dst + i), v, __ATOMIC_RELEASE);
                i += sizeof v;
            } else if (!(addr & 1) && end - i >= 2) {
                uint16_t v;
                memcpy(&v, after + i, sizeof v);
                __atomic_store_n((uint16_t *)(dst + i), v, __ATOMIC_RELEASE);
                i += sizeof v;
            } else {
                __atomic_store_n(dst + i, after[i], __ATOMIC_RELEASE);
                ++i;
            }
        }
    }
}

static const char *direct_gpu_delta(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n,
                                    rl_vm_delta_store store)
{
    for (size_t done = 0; done < n;) {
        direct_view *v = direct_view_at(addr + done);
        if (!v)
            return "GPU copyback lost direct view";
        uint64_t inside = addr + done - v->addr;
        size_t bytes = n - done;
        if (bytes > v->size - inside)
            bytes = v->size - inside;
        if (bytes > 65536)
            bytes = 65536;
        direct_alloc *a = v->alloc;
        uint64_t offset = v->offset + inside;
        if (offset > a->size || bytes > a->size - offset)
            return "GPU copyback outside direct allocation";
        if (!memcmp(before + done, after + done, bytes)) {
            done += bytes;
            continue;
        }
#if defined(__linux__)
        if (direct_delta_view(a)) {
            store(a->delta_view + offset, before + done, after + done, bytes);
            done += bytes;
            continue;
        }
        uint64_t pos = a->backing_offset + offset;
        size_t skip = pos % g_vm.host_page;
        void *view = mmap(NULL, skip + bytes, PROT_READ | PROT_WRITE, MAP_SHARED, g_direct_backing.fd,
                          (off_t)(pos - skip));
        if (view == MAP_FAILED)
            return "GPU copyback cannot map backing";
        a->mapped = true;
        store((uint8_t *)view + skip, before + done, after + done, bytes);
        if (munmap(view, skip + bytes)) {
            g_delta_unmap_failed = true;
            return "GPU copyback cannot unmap backing";
        }
#else
        store(a->backing.host + offset, before + done, after + done, bytes);
#endif
        done += bytes;
    }
    return NULL;
}

static const char *publish_delta(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked,
                                 rl_vm_delta_store store)
{
    if (!locked)
        pthread_mutex_lock(&g_lock);
    if (!g_pin.token)
        write_backstop_locked(addr, n);
    const char *reason = NULL;
    if (addr > g_vm.size || n > g_vm.size - addr)
        reason = "vm-delta-outside-space";
    for (size_t offset = 0; !reason && offset < n;) {
        uint64_t at = addr + offset;
        size_t bytes = RL_ORBIS_PAGE - at % RL_ORBIS_PAGE;
        if (bytes > n - offset)
            bytes = n - offset;
#if defined(__linux__)
        if (g_pin.token) {
            rl_vm_block b = rl_vm_query(&g_vm, at);
            if (b.size && bytes > b.size - (at - b.addr))
                bytes = b.size - (at - b.addr);
            if (gpu_direct_block(&b)) {
                const direct_view *v = direct_view_at(at);
                if (v && pin_overlaps(g_pin.physical, v->alloc->offset, v->alloc->size) &&
                    memcmp(before + offset, after + offset, bytes)) {
                    reason = "GPU copyback pinned allocation";
                    break;
                }
            }
        }
#endif
        if (memcmp(before + offset, after + offset, bytes) && !rl_orbis_compute_view_writable_locked(at, bytes))
            reason = "compute copyback needs a writable mapping";
        offset += bytes;
    }
    if (!reason && g_pin.token)
        write_backstop_locked(addr, n);
    size_t start = 0;
    for (size_t offset = 0; !reason && offset < n;) {
        uint64_t at = addr + offset;
        rl_vm_block b = rl_vm_query(&g_vm, at);
        size_t bytes = n - offset;
        if (bytes > b.size - (at - b.addr))
            bytes = b.size - (at - b.addr);
        if (gpu_direct_block(&b)) {
            if (start < offset)
                reason = rl_vm_kernel_delta_apply_checked(&g_vm, addr + start, before + start, after + start, offset - start, store);
            if (!reason && memcmp(before + offset, after + offset, bytes))
                reason = direct_gpu_delta(at, before + offset, after + offset, bytes, store);
            start = offset + bytes;
        }
        offset += bytes;
    }
    if (!reason && start < n)
        reason = rl_vm_kernel_delta_apply_checked(&g_vm, addr + start, before + start, after + start, n - start, store);
    if (!locked)
        pthread_mutex_unlock(&g_lock);
    return reason;
}

const char *rl_orbis_compute_publish(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked)
{
    return publish_delta(addr, before, after, n, locked, compute_delta_words);
}

const char *rl_orbis_draw_publish(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked)
{
    return publish_delta(addr, before, after, n, locked, direct_delta_words);
}

static void image_gpu_insert(image_gpu_range **p, image_gpu_range *r)
{
    while (*p && (*p)->end < r->start)
        p = &(*p)->next;
    while (*p && (*p)->start <= r->end) {
        image_gpu_range *old = *p;
        if (old->start < r->start)
            r->start = old->start;
        if (old->end > r->end)
            r->end = old->end;
        *p = old->next;
        free(old);
    }
    r->next = *p;
    *p = r;
}

static bool image_gpu_needs_split(image_gpu_range *r, uint64_t start, uint64_t end)
{
    while (r && r->end <= start)
        r = r->next;
    return r && r->start < start && r->end > end;
}

static void image_gpu_remove(image_gpu_range **p, uint64_t start, uint64_t end, image_gpu_range *split)
{
    while (*p && (*p)->end <= start)
        p = &(*p)->next;
    while (*p && (*p)->start < end) {
        image_gpu_range *r = *p;
        if (r->start < start) {
            if (r->end > end) {
                *split = (image_gpu_range){ r->next, end, r->end };
                r->next = split;
                r->end = start;
                return;
            }
            r->end = start;
            p = &r->next;
        } else if (r->end > end) {
            r->start = end;
            return;
        } else {
            *p = r->next;
            free(r);
        }
    }
}

static int image_protect(uint64_t start, uint64_t end, uint32_t prot)
{
    image_gpu_range *pending[2] = { NULL, NULL };
    for (unsigned i = 0; i < 2; ++i) {
        if (!(prot & g_image_gpu_bits[i]) && !image_gpu_needs_split(g_image_gpu[i], start, end))
            continue;
        pending[i] = malloc(sizeof *pending[i]);
        if (!pending[i]) {
            free(pending[0]);
            return RL_ORBIS_ENOMEM;
        }
        *pending[i] = (image_gpu_range){ .start = start, .end = end };
    }
    if (rl_vm_set(&g_vm, start, end - start, perm_of(prot), RL_ORBIS_TAG_IMAGE, RL_VM_KEEP)) {
        free(pending[0]);
        free(pending[1]);
        return RL_ORBIS_ENOMEM;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (prot & g_image_gpu_bits[i])
            image_gpu_insert(&g_image_gpu[i], pending[i]);
        else
            image_gpu_remove(&g_image_gpu[i], start, end, pending[i]);
    }
    return 0;
}

void rl_orbis_set_image_headers(const rl_orbis_segment *headers, size_t count)
{
    pthread_mutex_lock(&g_lock);
    g_image_headers = headers;
    g_image_header_count = count;
    pthread_mutex_unlock(&g_lock);
}

static const rl_orbis_segment *image_header_at(uint64_t addr)
{
    for (size_t i = 0; i < g_image_header_count; ++i) {
        const rl_orbis_segment *s = &g_image_headers[i];
        if (addr >= s->addr && addr - s->addr < page_up(s->size))
            return s;
    }
    return NULL;
}

/** Range rounding follows FreeBSD kern_mprotect, not a measured PS5 range contract.
 * https://github.com/freebsd/freebsd-src/blob/0c4dc10b29e8f3f51ef841ebd554366a40c22ce3/sys/vm/vm_mmap.c#L674-L703
 * PS5 13.60 flexible/direct protection observations (facts only):
 * https://github.com/boykopovar/AnyPS5/pull/6825
 */
int rl_orbis_ps5_mprotect(uint64_t addr, uint64_t len, uint32_t prot, const char **kind, const char **reason)
{
    if (!len || len > UINT64_MAX - addr || addr + len > UINT64_MAX - (RL_ORBIS_PAGE - 1))
        return RL_ORBIS_EINVAL;
    uint64_t start = addr & ~(uint64_t)(RL_ORBIS_PAGE - 1), end = page_up(addr + len);
    pthread_mutex_lock(&g_lock);
    wait_for_address(start, end - start);
    uint64_t tag = start < g_stub_base ? rl_vm_query(&g_vm, start).tag : 0;
    const uint64_t first = tag & FLEX_TAG_MASK;
    *kind = protection_kind(tag);
    const uint32_t allowed = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    bool legacy = prot == (allowed & ~RL_ORBIS_PROT_WRITE) + RL_ORBIS_AMPR_READ + RL_ORBIS_AMPR_WRITE;
    direct_view *view = first == DIRECT_TAG ? direct_view_at(start) : NULL;
    if (end > g_stub_base) {
        *reason = "outside supported guest mapping range";
    } else if (view && view->gpu_only && prot != (RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE)) {
        *reason = "unverified GPU-only view protection change";
    } else if ((prot & ~allowed) && !(legacy && addr == start && len == end - start && view &&
                                      start == view->addr && end - start == view->size)) {
        *reason = "unsupported protection";
    } else if (!first) {
        *reason = "unmapped gap";
    } else if (first == RL_ORBIS_TAG_IMAGE && !(prot & (RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE))) {
        *reason = "request must retain CPU read";
    } else if (first != FLEX_TAG && first != DIRECT_TAG && first != RL_ORBIS_TAG_IMAGE) {
        *reason = "unverified backing";
    }
    uint32_t effective = legacy ? prot : direct_protection(prot);
    uint32_t image_max = 0;
    for (uint64_t at = start; !*reason && at < end;) {
        rl_vm_block block = rl_vm_query(&g_vm, at);
        uint64_t next = block.addr + block.size;
        if (!block.tag) {
            *reason = "unmapped gap";
        } else if ((block.tag & FLEX_TAG_MASK) != first) {
            *reason = "mixed mappings";
        } else if (first == DIRECT_TAG && (block.tag & ~FLEX_PROT_MASK) != (tag & ~FLEX_PROT_MASK)) {
            *reason = "crosses direct views";
        } else if (first == RL_ORBIS_TAG_IMAGE) {
            const rl_orbis_segment *s = image_header_at(at);
            if (!s) {
                *reason = "no loaded image segment header";
            } else {
                uint64_t segment_end = s->addr + page_up(s->size);
                if (segment_end < next)
                    next = segment_end;
                if (s->prot != RL_ORBIS_PROT_READ && s->prot != (RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE))
                    *reason = "image header access is not read or read/write";
                else if (image_max && image_max != s->prot)
                    *reason = "mixed image header access";
                else if ((effective & (RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE)) & ~s->prot)
                    *reason = "CPU access exceeds image header";
                image_max = s->prot;
            }
        }
        at = next;
    }
    int rc = *reason ? RL_ORBIS_EOPNOTSUPP : 0;
    if (first == RL_ORBIS_TAG_IMAGE) {
        if (!rc)
            rc = image_protect(start, end, effective);
        bool report = !rc && !g_image_gpu_assumed;
        if (!rc)
            g_image_gpu_assumed = true;
        pthread_mutex_unlock(&g_lock);
        if (report)
            rl_log(RL_LOG_WARN, "orbis-assume", "sceKernelMprotect: data image protection within segment header access is inferred, not measured");
        return rc;
    }
    for (uint64_t at = start; !rc && at < end;) {
        rl_vm_block block = rl_vm_query(&g_vm, at);
        uint64_t next = block.addr + block.size < end ? block.addr + block.size : end;
        if (rl_vm_set(&g_vm, at, next - at, perm_of(effective), flex_tag(block.tag, effective), RL_VM_KEEP))
            rc = RL_ORBIS_ENOMEM;
        at = next;
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

static int direct_page_types(direct_alloc *alloc, const char **reason)
{
    if (alloc->page_types)
        return 0;
    const size_t count = (size_t)(alloc->size / RL_ORBIS_PAGE);
    alloc->page_types = malloc(count);
    if (!alloc->page_types) {
        *reason = "could not retain the physical memory type";
        return RL_ORBIS_ENOMEM;
    }
    memset(alloc->page_types, (uint8_t)alloc->type, count);
    return 0;
}

static int mtypeprotect_inferred(uint64_t addr, uint64_t len, uint32_t prot, const char **reason)
{
    const uint64_t end = addr + len;
    const direct_view *v = direct_view_at(addr);
    if (!v || v->gpu_only || v->alloc->amm_owned || end > v->span.end ||
        ((addr | len) & ((UINT64_C(1) << 16) - 1)) ||
        len < (UINT64_C(1) << 24) || len >= (UINT64_C(1) << 25) ||
        ((addr | len) & (g_vm.host_page - 1))) {
        *reason = "unmeasured memory type or protection";
        return RL_ORBIS_EOPNOTSUPP;
    }
    const uint64_t tag = rl_vm_query(&g_vm, addr).tag;
    for (uint64_t at = addr; at < end;) {
        const rl_vm_block b = rl_vm_query(&g_vm, at);
        const uint64_t next = b.addr + b.size < end ? b.addr + b.size : end;
        if ((b.tag & FLEX_TAG_MASK) != DIRECT_TAG || (b.tag & ~FLEX_PROT_MASK) != (tag & ~FLEX_PROT_MASK)) {
            *reason = "unmeasured memory type or protection";
            return RL_ORBIS_EOPNOTSUPP;
        }
        at = next;
    }
    direct_alloc *alloc = v->alloc;
    if (alloc->type != RL_ORBIS_DIRECT_CACHED && direct_page_types(alloc, reason))
        return RL_ORBIS_ENOMEM;
    const uint32_t effective = direct_protection(prot);
    if (rl_vm_set(&g_vm, addr, len, perm_of(effective), flex_tag(tag, effective), RL_VM_KEEP)) {
        *reason = "could not update host protection";
        return RL_ORBIS_EIO;
    }
    if (alloc->page_types) {
        const uint64_t first = (v->offset + addr - v->addr) / RL_ORBIS_PAGE;
        memset(alloc->page_types + first, RL_ORBIS_DIRECT_CACHED, (size_t)(len / RL_ORBIS_PAGE));
    }
    return 0;
}

/** FW 13.60 mtype.c:25-67,87-108 and mtype.console.log:14-36 in gist
 * 810385b1955e6c721b8d7eda2d629791. The probe queries type by physical offset
 * and protection by VA. Physical type is metadata on the coherent host. */
int rl_orbis_ps5_mtypeprotect(uint64_t addr, uint64_t len, uint8_t type, uint32_t prot, bool inferred, const char **reason)
{
    if (!len || ((addr | len) & (RL_ORBIS_PAGE - 1)) || addr >= g_stub_base || len > g_stub_base - addr) {
        *reason = inferred ? "unmeasured memory type or protection" : "unverified range or alignment";
        return RL_ORBIS_EOPNOTSUPP;
    }
    const uint64_t end = addr + len;
    pthread_mutex_lock(&g_lock);
    wait_for_address(addr, len);
    if (inferred) {
        int rc = mtypeprotect_inferred(addr, len, prot, reason);
        pthread_mutex_unlock(&g_lock);
        return rc;
    }
    direct_alloc *alloc = NULL;
    bool flexible = false;
    for (uint64_t at = addr; at < end;) {
        rl_vm_block b = rl_vm_query(&g_vm, at);
        const uint64_t next = b.addr + b.size < end ? b.addr + b.size : end;
        if (is_flex(b.tag)) {
            flexible = true;
        } else if (b.tag) {
            if ((b.tag & FLEX_TAG_MASK) != DIRECT_TAG) {
                *reason = "unverified backing kind";
                break;
            }
            direct_view *v = direct_view_at(at);
            if (v && v->gpu_only) {
                *reason = "unverified GPU-only view type change";
                break;
            }
            if (!v || (alloc && v->alloc != alloc)) {
                *reason = "range crosses distinct direct allocations";
                break;
            }
            if ((at | next) & (g_vm.host_page - 1)) {
                *reason = "range exceeds host page granularity";
                break;
            }
            alloc = v->alloc;
        }
        at = next;
    }
    int rc = (*reason || flexible) ? RL_ORBIS_EOPNOTSUPP : 0;
    if (!rc && !alloc && type != 0) {
        *reason = "unverified type for a wholly unmapped range";
        rc = RL_ORBIS_EOPNOTSUPP;
    }
    if (!rc && alloc && (!type || alloc->type != 0)) {
        *reason = "unverified direct memory type transition";
        rc = RL_ORBIS_EOPNOTSUPP;
    }
    if (!rc && alloc)
        rc = direct_page_types(alloc, reason);
    const uint32_t effective = direct_protection(prot);
    for (uint64_t at = addr; !rc && alloc && at < end;) {
        rl_vm_block b = rl_vm_query(&g_vm, at);
        const uint64_t next = b.addr + b.size < end ? b.addr + b.size : end;
        if (b.tag) {
            direct_view *v = direct_view_at(at);
            if (rl_vm_set(&g_vm, at, next - at, perm_of(effective), flex_tag(b.tag, effective), RL_VM_KEEP)) {
                *reason = "could not update host protection";
                rc = RL_ORBIS_EIO;
            } else {
                const uint64_t first = (v->offset + at - v->addr) / RL_ORBIS_PAGE;
                memset(alloc->page_types + first, type, (size_t)((next - at) / RL_ORBIS_PAGE));
            }
        }
        at = next;
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

typedef struct flex_info {
    uint64_t start, end, offset;
    uint32_t protection, memory_type;
    uint8_t attributes;
    char name[RL_ORBIS_FLEX_NAME_SIZE];
    uint8_t reserved[7];
} flex_info;

_Static_assert(sizeof(flex_info) == RL_ORBIS_VQUERY_SIZE, "VirtualQuery record size");

/** Mode-zero records measured by obSCEne de5efc40, memory.c:111-245 and
 * report-20261013-172400.log:5603-5635. For direct subviews the offset belongs
 * to the view start by inference, and adjacent views are not coalesced. */
static bool query_ps5_mapping(uint64_t addr, rl_vm_block b, flex_info *info)
{
    if ((b.tag & FLEX_TAG_MASK) == DIRECT_TAG) {
        direct_view *v = direct_view_at(addr);
        if (!v || b.addr < v->addr || b.addr + b.size > v->addr + v->size)
            return false;
        uint64_t start = b.addr, end = b.addr + b.size;
        uint32_t type = direct_type_at(v, addr);
        if (v->alloc->page_types) {
            uint64_t page = addr & ~(uint64_t)(RL_ORBIS_PAGE - 1);
            start = page;
            end = page + RL_ORBIS_PAGE;
            while (start > b.addr && direct_type_at(v, start - RL_ORBIS_PAGE) == type)
                start -= RL_ORBIS_PAGE;
            while (end < b.addr + b.size && direct_type_at(v, end) == type)
                end += RL_ORBIS_PAGE;
        }
        *info = (flex_info){ .start = start, .end = end,
            .offset = v->alloc->offset + v->offset + start - v->addr,
            .protection = (uint32_t)(b.tag >> FLEX_PROT_SHIFT), .memory_type = type,
            .attributes = 0x12, .name = "anon" };
        return true;
    }
    if (b.tag == RL_ORBIS_TAG_IMAGE && b.perm == (RL_VM_R | RL_VM_X)) {
        const rl_orbis_segment *s = image_header_at(addr);
        if (s && s->prot == RL_ORBIS_PROT_EXEC && s->addr == b.addr && page_up(s->size) == b.size) {
            *info = (flex_info){ .start = b.addr, .end = b.addr + b.size,
                .protection = RL_ORBIS_PROT_EXEC, .attributes = 0x11, .name = "executable" };
            return true;
        }
    }
    if (b.tag == RL_ORBIS_TAG_STACK && b.perm == RL_VM_RW) {
        const rl_orbis_thread *t = rl_orbis_self();
        if (t && t->is_main && t->stack == b.addr && page_up(t->stack_len) == b.size) {
            *info = (flex_info){ .start = b.addr, .end = b.addr + b.size,
                .protection = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE, .attributes = 0x15, .name = "main stack" };
            return true;
        }
    }
    return false;
}

static int query_mapping(uint64_t addr, flex_info *info, const char **kind)
{
    if (g_ps5_space && addr >= g_stub_base)
        return RL_ORBIS_FIXED_RANGE;
    if (addr >= g_vm.size)
        return RL_ORBIS_EACCES;
    rl_vm_block b = rl_vm_query(&g_vm, addr);
    if (!b.tag)
        return RL_ORBIS_EACCES;
    if (is_reservation(b.tag))
        return RL_ORBIS_QUERY_RESERVED;
    if (!is_flex(b.tag)) {
        if (g_ps5_space && kind) {
            if (query_ps5_mapping(addr, b, info))
                return 0;
            *kind = protection_kind(b.tag);
        }
        return RL_ORBIS_EOPNOTSUPP;
    }
    *info = (flex_info){ .start = b.addr, .end = b.addr + b.size, .attributes = 1 };
    info->protection = (uint32_t)(b.tag >> FLEX_PROT_SHIFT);
    uint64_t identity = b.tag & ~FLEX_PROT_MASK;
    const char *name = flex_name_find(identity);
    if (name)
        memcpy(info->name, name, sizeof info->name);
    else
        snprintf(info->name, sizeof info->name, "anon:%012" PRIx64, identity >> FLEX_TAG_SHIFT);
    return 0;
}

int rl_orbis_vquery(uint64_t addr, uint64_t out, const char **kind)
{
    pthread_mutex_lock(&g_lock);
    flex_info info;
    int rc = query_mapping(addr, &info, kind);
    if (!rc && (!user_access(out, sizeof info, RL_VM_W) || !rl_orbis_write(out, &info, sizeof info)))
        rc = RL_ORBIS_EFAULT;
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rl_orbis_flex_query_protection(uint64_t addr, uint64_t start, uint64_t end, uint64_t prot)
{
    pthread_mutex_lock(&g_lock);
    flex_info info;
    const direct_view *view = direct_view_at(addr);
    rl_vm_block block = addr < g_stub_base ? rl_vm_query(&g_vm, addr) : (rl_vm_block){ 0 };
    int rc = 0;
    if (view) {
        info = (flex_info){ .start = block.addr, .end = block.addr + block.size,
                            .protection = (uint32_t)(block.tag >> FLEX_PROT_SHIFT) };
    } else if (g_ps5_space && block.tag == RL_ORBIS_TAG_IMAGE &&
               (block.perm == RL_VM_R || block.perm == RL_VM_RW) && image_header_at(addr)) {
        info = (flex_info){ .start = block.addr, .end = block.addr + block.size };
        uint32_t gpu = image_gpu_at(addr, &info.start, &info.end);
        info.protection = RL_ORBIS_PROT_READ | (block.perm & RL_VM_W ? RL_ORBIS_PROT_WRITE : 0) | gpu;
    } else {
        rc = query_mapping(addr, &info, NULL);
    }
    if (!rc && (!user_access(start, sizeof info.start, RL_VM_W) || !user_access(end, sizeof info.end, RL_VM_W) ||
                !user_access(prot, sizeof info.protection, RL_VM_W) || !rl_orbis_write(start, &info.start, sizeof info.start) ||
                !rl_orbis_write(end, &info.end, sizeof info.end) || !rl_orbis_write(prot, &info.protection, sizeof info.protection)))
        rc = RL_ORBIS_EFAULT;
    pthread_mutex_unlock(&g_lock);
    return rc;
}
