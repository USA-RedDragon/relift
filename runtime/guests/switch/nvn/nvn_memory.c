/** The only NVN translation unit with mutable access to guest bytes. */
#include "nvn_entry.h"
#include "nvn_vk.h"
void nvn_restore_pages(uint64_t addr, const void *src, uint64_t n);
void nvn_land_bytes(const uint8_t *dst, const void *src, size_t size);

/** The one stream-order gate for guest writes. A report reserves its place on enqueue;
 * publishing the surviving bytes cannot cancel a newer report. Likewise a mirror landing
 * only exposes an earlier device write, never a second write after a later Begin. A shader
 * binding or a predicted range invalidates a baked stride but proves no byte overwritten. Returns false for a
 * rejected range, so callers that copy bytes can report that the write did not land. */
bool nvn_notify_write(uint64_t guest, uint64_t size, nvn_write_kind kind, const void *src)
{
    /* GPU dependencies may describe virtual ranges without CPU backing. Only an actual
     * byte destination requires the VM; never let a metadata interval wrap either. */
    if (!size || size > UINT64_MAX - guest ||
        (src && !nvn_guest_range((nvn_guest_view){ 0 }, guest, size, &guest)))
        return false;
    if (kind == NVN_WRITE_CPU || kind == NVN_WRITE_TRACKED || kind == NVN_WRITE_DEVICE || kind == NVN_WRITE_REPORT)
        nvn_counters_overwrite(guest, size);
    if (kind == NVN_WRITE_REPORT)
        nvn_mirror_supersede(guest, size);
    if (kind != NVN_WRITE_LANDING && kind != NVN_WRITE_READBACK)
        nvn_xfb_stride_written(guest, size);
    if (src)
        memmove(hos.vm.base + guest, src, size);
    if (kind == NVN_WRITE_DEVICE || kind == NVN_WRITE_BOUND || kind == NVN_WRITE_READBACK)
        nvn_track_write_range(guest, size);
    else if (kind == NVN_WRITE_CPU || kind == NVN_WRITE_PUBLISH || kind == NVN_WRITE_LANDING)
        nvn_mark_dirty((nvn_guest_view){ 0 }, guest, size);
    /* NVN_WRITE_REPORT is marked in the report queue, not as a device dependency.
     * NVN_WRITE_TRACKED and PUBLISH_TRACKED mark through nvn_track_write itself. */
    return true;
}

void nvn_copy(nvn_guest_view view, uint64_t addr, const void *src, size_t size)
{
    if (nvn_guest_range(view, addr, size, &addr))
        nvn_notify_write(addr, size, NVN_WRITE_CPU, src);
}

void nvn_fill(nvn_guest_view view, uint64_t addr, int byte, size_t size)
{
    if (!nvn_guest_range(view, addr, size, &addr))
        return;
    nvn_notify_write(addr, size, NVN_WRITE_TRACKED, NULL);
    memset(hos.vm.base + addr, byte, size);
    nvn_mark_dirty((nvn_guest_view){ 0 }, addr, size);
}

void nvn_publish(nvn_guest_view view, uint64_t addr, unsigned n, uint64_t value, uint64_t ticks)
{
    if (!nvn_guest_range(view, addr, n, &addr))
        return;
    uint8_t *p = hos.vm.base + addr;
    if (n == 16) {
        __atomic_store_n((uint64_t *)p, value, __ATOMIC_RELAXED);
        __atomic_store_n((uint64_t *)(p + 8), ticks, __ATOMIC_RELEASE);
    } else if (n == 8)
        __atomic_store_n((uint64_t *)p, value, __ATOMIC_RELEASE);
    else if (n == 4)
        __atomic_store_n((uint32_t *)p, (uint32_t)value, __ATOMIC_RELEASE);
    else
        __atomic_store_n(p, (uint8_t)value, __ATOMIC_RELEASE);
    nvn_notify_write(addr, n, NVN_WRITE_PUBLISH, NULL);
}

uint32_t nvn_signal_word(nvn_guest_view view, uint64_t addr, uint32_t value, bool add, nvn_write_kind kind)
{
    if (!nvn_guest_range(view, addr, sizeof(uint32_t), &addr))
        return 0;
    uint32_t *word = (uint32_t *)(hos.vm.base + addr);
    if (kind == NVN_WRITE_CPU)
        nvn_notify_write(addr, sizeof *word, NVN_WRITE_TRACKED, NULL);
    if (add)
        value = __atomic_add_fetch(word, value, __ATOMIC_RELEASE);
    else
        __atomic_store_n(word, value, __ATOMIC_RELEASE);
    nvn_notify_write(addr, sizeof *word, NVN_WRITE_LANDING, NULL);
    return value;
}

/** Physical completion only. Reserved before taking the capture lock or arming a readback.
 * The destination can be a temporarily relocated page in a signal handler; no locks or callbacks. */
void nvn_land_bytes(const uint8_t *dst, const void *src, size_t size)
{
    memmove((void *)dst, src, size);
}

int nvn_call_guest(rl_ctx *c, const uint8_t *mem, uint64_t fn)
{
    return rl_call_guest(c, (uint8_t *)mem, fn);
}

void nvn_st8(nvn_guest_view view, uint64_t a, uint8_t v)
{
    uint8_t bytes[sizeof v];
    rl_st8(bytes, 0, v);
    nvn_copy(view, a, bytes, sizeof bytes);
}

void nvn_st16(nvn_guest_view view, uint64_t a, uint16_t v)
{
    uint8_t bytes[sizeof v];
    rl_st16(bytes, 0, v);
    nvn_copy(view, a, bytes, sizeof bytes);
}

void nvn_st32(nvn_guest_view view, uint64_t a, uint32_t v)
{
    uint8_t bytes[sizeof v];
    rl_st32(bytes, 0, v);
    nvn_copy(view, a, bytes, sizeof bytes);
}

void nvn_st64(nvn_guest_view view, uint64_t a, uint64_t v)
{
    uint8_t bytes[sizeof v];
    rl_st64(bytes, 0, v);
    nvn_copy(view, a, bytes, sizeof bytes);
}

/** Restore the very same bytes after replacing a placed mapping. No new logical writer. */
void nvn_restore_pages(uint64_t addr, const void *src, uint64_t n)
{
    rl_vm_kernel_write(&hos.vm, addr, src, n);
}

/* Preserve rl_fn's ABI without function-pointer casts. Hand the implementation a read-only view. */
#define NVN_FORWARD(name) uint64_t nvn_entry_##name(rl_ctx *c, uint8_t *m) { return nvnh_##name(c, m); }
#define NVN_ABI(name) \
    NVN_FORWARD(name) \
    uint64_t nvn_drained_##name(rl_ctx *c, uint8_t *m) { return nvn_drain_##name(c, m); }
#define NVN_ABI_RECORDED(op, name) NVN_ABI(name)
NVN_PROCS(NVN_ABI)
NVN_RECORDED(NVN_ABI_RECORDED)
NVN_FORWARD(NvRmGpuMappingModify)
NVN_FORWARD(NvRmMemHandleAllocNativeImage)
#undef NVN_FORWARD
#undef NVN_ABI
#undef NVN_ABI_RECORDED
uint64_t nvn_entry_zero(rl_ctx *c, uint8_t *m) { return nvn_zero(c, m); }

/*
 * One function per slot: miss_<g><a><b><c><d> is slot (g - 1) * 256 + the
 * base-4 number abcd, so the list below names them in slot order.
 */
#define MISS_SLOT(t)                                                                                                   \
    (((t) / 10000 - 1) * 256 + ((t) / 1000 % 10) * 64 + ((t) / 100 % 10) * 16 + ((t) / 10 % 10) * 4 + (t) % 10)
#define EACH4(M, i) M(i##0) M(i##1) M(i##2) M(i##3)
#define EACH16(M, i) EACH4(M, i##0) EACH4(M, i##1) EACH4(M, i##2) EACH4(M, i##3)
#define EACH64(M, i) EACH16(M, i##0) EACH16(M, i##1) EACH16(M, i##2) EACH16(M, i##3)
#define EACH256(M, i) EACH64(M, i##0) EACH64(M, i##1) EACH64(M, i##2) EACH64(M, i##3)
#define EACH_SLOT(M) EACH256(M, 1) EACH256(M, 2) EACH256(M, 3) EACH256(M, 4)

#define MISS1(i)                                                                                                       \
    static uint64_t miss_##i(rl_ctx *c, uint8_t *mem) { return nvn_miss(c, mem, MISS_SLOT(i)); }
EACH_SLOT(MISS1)

/** @brief Each slot's own function, which the counting functions of RELIFT_NVN_STATS call after counting. */
rl_fn nvn_slot_fns[RL_NVN_SLOTS];

#define COUNT1(i)                                                                                                      \
    static uint64_t count_##i(rl_ctx *c, uint8_t *mem)                                                                 \
    {                                                                                                                  \
        nvn_stats_call(MISS_SLOT(i));                                                                                  \
        return nvn_slot_fns[MISS_SLOT(i)](c, mem);                                                                         \
    }
EACH_SLOT(COUNT1)

#define MISS_REF(i) miss_##i,
#define COUNT_REF(i) count_##i,
rl_fn const nvn_misses[RL_NVN_SLOTS] = { EACH_SLOT(MISS_REF) };
rl_fn const nvn_counts[RL_NVN_SLOTS] = { EACH_SLOT(COUNT_REF) };

#define CALLBACK(i) static uint64_t entry_##i(rl_ctx *c, uint8_t *m) { return nvn_dlss_fn(i)(c, m); }
CALLBACK(0)
CALLBACK(1)
CALLBACK(2)
CALLBACK(3)
CALLBACK(4)
CALLBACK(5)
CALLBACK(6)
CALLBACK(7)
CALLBACK(8)
CALLBACK(9)
CALLBACK(10)
CALLBACK(11)
CALLBACK(12)
CALLBACK(13)
CALLBACK(14)
CALLBACK(15)
CALLBACK(16)
CALLBACK(17)
CALLBACK(18)
CALLBACK(19)
CALLBACK(20)
#undef CALLBACK

rl_fn nvn_dlss_callback(uint32_t i)
{
    static const rl_fn fns[NVN_DLSS_CALLBACKS] = {
        entry_0,  entry_1,  entry_2,  entry_3,  entry_4,  entry_5,  entry_6,
        entry_7,  entry_8,  entry_9,  entry_10, entry_11, entry_12, entry_13,
        entry_14, entry_15, entry_16, entry_17, entry_18, entry_19, entry_20,
    };
    return i < NVN_DLSS_CALLBACKS ? fns[i] : NULL;
}