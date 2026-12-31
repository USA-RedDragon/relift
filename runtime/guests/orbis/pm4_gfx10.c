/**
 * @file pm4_gfx10.c
 * @brief The PS5 profile of the PM4 front end (gfx10.3): the SH, context
 * and uconfig windows of Mesa's sid.h (gfx9 and later have no SET_CONFIG_REG,
 * so no config range), the shared handlers, and the gfx9+ synchronisation
 * packets AGC builds on: RELEASE_MEM and ACQUIRE_MEM. EVENT_WRITE_EOP and
 * INDEX_TYPE, which gfx9 dropped, stay unhandled.
 *
 * The front end runs every draw and dispatch to completion before it reads
 * the next packet, so the work a release waits for is already done and the
 * caches an acquire or a release's GCR fields name hold nothing stale:
 * ACQUIRE_MEM validates its controls without waiting, and RELEASE_MEM
 * writes its value at once. Packet layouts are those Mesa emits for gfx10
 * (MIT, facts only): RELEASE_MEM's body is the event control word, the data
 * control word (DST_SEL 17:16, INT_SEL 26:24, DATA_SEL 31:29), the address
 * low and high, the data low and high and the interrupt context id;
 * ACQUIRE_MEM's is CP_COHER_CNTL, the size low and high, the base low and
 * high, the poll interval and GCR_CNTL.
 */
#include "pm4.h"
#include "pm4_shadow.h"
#include "fast_writer.h"
#include "orbis_int.h"
#include "surface_gfx10.h"
#include "color_format.h"

#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum {
    RELEASE_MEM = 0x49,
    ACQUIRE_MEM = 0x58,
    RELEASE_MEM_BODY = 7,
    ACQUIRE_MEM_BODY = 7,
    DATA_DISCARD = 0,
    DATA_32 = 1,
    DATA_64 = 2,
    DATA_TIMESTAMP = 3,
    DATA_REALTIME = 4,
    DST_MEM = 0,
    DST_TC_L2 = 1,
};

unsigned rl_orbis_gfx10_release_index(unsigned event, unsigned gcr, unsigned sel)
{
    switch (event) {
    case 4: case 0x14: case 0x28: case 0x29: case 0x2b: case 0x2d:
        return 5;
    case 0x2f: case 0x30:
        return !gcr && (sel == DATA_32 || sel == DATA_64) ? 6 : 0;
    default:
        return 0;
    }
}

static bool copy_data(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    rl_shadow_stop(SH_DMA);
    const char *name = p->acb || p->mec_end ? "sceAgcAcbCopyData" : "sceAgcDcbCopyData";
    if (k->header != 0xc0044000 || k->count != 5 || !p->ordered_memory || !rl_orbis_local_control(name))
        return rl_orbis_pm4_fail(p, k, "opcode 0x40: COPY_DATA requires ordered memory and %s opt-in", name);
    const uint32_t *w = k->body;
    const unsigned sel = w[0] & 15;
    const size_t n = w[0] & 0x10000 ? 8 : 4;
    const uint64_t src = (uint64_t)w[2] << 32 | w[1], dst = (uint64_t)w[4] << 32 | w[3];
    if ((w[0] & ~0x0601600fu) != 0x100200 || (sel != 2 && sel != 5) || (dst & (n - 1)) ||
        (sel == 2 && (src & (n - 1))) || (sel == 5 && n == 4 && w[2]))
        return rl_orbis_pm4_fail(p, k, "unsupported COPY_DATA selector, control or alignment");
    const char *why = rl_orbis_dma_ranges(src, dst, n, sel == 5);
    if (why)
        return rl_orbis_pm4_fail(p, k, "COPY_DATA: %s", why);
    uint64_t value = src;
    if ((sel != 5 && !rl_shadow_read(p, SH_DMA, src, &value, n)) || !rl_shadow_write(p, SH_DMA, dst, &value, n))
        return rl_orbis_pm4_fail(p, k, "COPY_DATA transfer failed");
    return true;
}

static bool dma_data(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    rl_shadow_stop(SH_DMA);
    const bool mec = p->acb || p->mec_end;
    const char *name = mec ? "sceAgcAcbDmaData" : "sceAgcDcbDmaData";
    const uint32_t *w = k->body;
    if (k->header != 0xc0055000 || k->count != 6 || !p->ordered_memory || !rl_orbis_local_control(name) ||
        (w[0] & ~0x66306000u) != (mec ? 0 : 0x80000000u) || (w[5] & 0x3c000000))
        return rl_orbis_pm4_fail(p, k, "opcode 0x50: unverified DMA_DATA form or ordering for %s", name);
    const unsigned from = (w[0] >> 29) & 3, to = (w[0] >> 20) & 3;
    const size_t n = w[5] & 0x3ffffff;
    const uint64_t src = (uint64_t)w[2] << 32 | w[1], dst = (uint64_t)w[4] << 32 | w[3];
    if (!mec && w[0] == 0x80000000 && !src && !dst && !w[5])
        return true;
    if (from == 1 || (to != 0 && to != 3) || (from == 2 && (w[2] || ((dst | n) & 3))))
        return rl_orbis_pm4_fail(p, k, "unsupported DMA_DATA selector or fill alignment");
    const char *why = rl_orbis_dma_ranges(src, dst, n, from == 2);
    if (why)
        return rl_orbis_pm4_fail(p, k, "%s", why);
    uint8_t local[256];
    uint8_t *data = n <= sizeof local ? local : malloc(n);
    if (!data)
        return rl_orbis_pm4_fail(p, k, "DMA_DATA staging allocation failed");
    if (from == 2) {
        for (size_t i = 0; i < n; i += 4)
            memcpy(data + i, w + 1, 4);
    }
    bool ok = (from == 2 || rl_shadow_read(p, SH_DMA, src, data, n)) && rl_shadow_write(p, SH_DMA, dst, data, n);
    if (data != local)
        free(data);
    return ok || rl_orbis_pm4_fail(p, k, "DMA_DATA transfer failed");
}

static bool local_release_mem(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    const uint32_t *w = k->body;
    unsigned dst = (w[1] >> 16) & 3, intr = (w[1] >> 24) & 7, sel = w[1] >> 29;
    unsigned event = w[0] & 63, gcr = (w[0] >> 12) & 0xfff, index = (w[0] >> 8) & 15;
    unsigned expected = rl_orbis_gfx10_release_index(event, gcr, sel);
    uint64_t addr = ((uint64_t)w[3] << 32) | w[2];
    uint64_t value = ((uint64_t)w[5] << 32) | w[4];
    const char *why = rl_orbis_gcr_error(gcr, true, true);
    if (why)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM GCR=0x%x range=full %s", gcr, why);
    if ((k->header & 255) || (w[0] & ~0x06fff73fu) || !expected || index != expected ||
        (w[1] & ~0xe7030000u) || w[6] || dst > DST_TC_L2 || addr >> 48)
        return rl_orbis_pm4_fail(p, k, "unsupported RELEASE_MEM event=%#x index=%u gcr=%#x dst=%u sel=%u intr=%u",
                                 event, index, gcr, dst, sel, intr);
    if (intr > 3 || (intr == 1 && sel) || (intr >= 2 && !sel))
        return rl_orbis_pm4_fail(p, k, "unsupported RELEASE_MEM interrupt select %u", intr);
    bool interrupt = intr == 1 || intr == 2;
    if (interrupt && !p->cb.interrupt)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM interrupt select %u with no interrupt callback", intr);
    bool timed = sel == DATA_TIMESTAMP || sel == DATA_REALTIME;
    uint64_t (*clock_fn)(void *) = sel == DATA_REALTIME ? p->cb.realtime : p->cb.timestamp;
    if (timed && !clock_fn)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM timestamp with no clock (data select %u)", sel);
    size_t n = sel == DATA_32 ? 4 : sel == DATA_64 || timed ? 8 : 0;
    if (sel != DATA_DISCARD && !n)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM with data select %u", sel);
    if (n && (!addr || addr % n))
        return rl_orbis_pm4_fail(p, k, "invalid RELEASE_MEM label address or alignment for %zu-byte write", n);
    if (gcr && (!p->cb.acquire_range || !p->cb.acquire_range(0, 0)))
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM GCR=0x%x range=full synchronization failed", gcr);
    if (timed)
        value = clock_fn(p->cb.user);
    if (n && !rl_orbis_pm4_release_label(p, addr, &value, n))
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM label not mapped for %zu-byte write", n);
    if (interrupt && !p->cb.interrupt(p->cb.user, p, addr, value))
        return rl_orbis_pm4_fail(p, k, "the RELEASE_MEM interrupt failed");
    return true;
}

static bool release_mem(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    rl_shadow_stop(SH_RELEASE);
    if (k->count != RELEASE_MEM_BODY)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM with %" PRIu32 " dwords, want %u", k->count, RELEASE_MEM_BODY);
    uint32_t cntl = k->body[1];
    if (p->cb.agc_eop_event && ((cntl >> 24) & 7) == 2) {
        const uint32_t *w = k->body;
        uint64_t label = (uint64_t)w[3] << 32 | w[2];
        uint64_t data = (uint64_t)w[5] << 32 | w[4];
        if (k->header != 0xc0064900 || w[0] != 0x06200504 || cntl != 0x42000000 || w[6] ||
            !label || label >> 48 || (label & 7) || !p->ordered_memory || p->acb || p->mec_end)
            return rl_orbis_pm4_fail(p, k, "unsupported AGC release interrupt shape");
        if (!p->cb.acquire_range || !p->cb.acquire_range(0, 0) || !rl_orbis_pm4_release_label(p, label, &data, sizeof data))
            return rl_orbis_pm4_fail(p, k, "AGC interrupt release synchronization or label failed");
        return p->cb.agc_eop_event() || rl_orbis_pm4_fail(p, k, "AGC interrupt has no registered queue");
    }
    if (!p->mec_end) {
        const uint32_t *w = k->body;
        bool measured = k->header == 0xc0064900u && (w[0] == 0x500 || w[0] == 0x501 || w[0] == 0x52b) &&
                        !(cntl | w[2] | w[3] | w[4] | w[5] | w[6]);
        bool clock = (cntl >> 29) == DATA_REALTIME;
        if (!measured && (clock ? rl_orbis_local_control("AgcReleaseClock") : rl_orbis_local_control("sceAgcCbReleaseMem")))
            return local_release_mem(p, k);
    }
    unsigned dst = (cntl >> 16) & 3, intr = (cntl >> 24) & 7, sel = cntl >> 29;
    uint64_t addr = ((uint64_t)k->body[3] << 32) | k->body[2];
    uint64_t value = ((uint64_t)k->body[5] << 32) | k->body[4];
    uint32_t op = k->body[0];
    unsigned event = op & 63, index = (op >> 8) & 15, gcr = (op >> 12) & 0xfff;
    bool done = event == 47 || event == 48;
    bool timestamp = event == 4 || event == 20 || event == 40 || event == 43 || event == 45;
    bool empty = (op == 0x500 || op == 0x501) && !cntl && !addr && !value;
    if (k->header & 255)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM header control %#x", k->header & 255);
    if ((op & ~0x06ffffbfu) || (!done && !timestamp && !empty) || index != (done ? 6u : 5u))
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM unsupported event %u index %u control %#x", event, index, op);
    if ((done && gcr) || (gcr & 0xf0) || (gcr >> 10) == 3)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM unsupported GCR_CNTL %#x", gcr);
    if (cntl & ~0xe7030000u)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM unsupported data control %#x", cntl);
    if (k->body[6])
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM unsupported interrupt context");
    if (intr > 3 || (intr == 1 && sel) || (intr >= 2 && !sel))
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM unsupported interrupt select %u with data select %u", intr, sel);
    bool interrupt = intr == 1 || intr == 2;
    if (interrupt && !p->cb.interrupt)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM interrupt select %u with no interrupt callback", intr);
    if (dst != DST_MEM && dst != DST_TC_L2)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM to destination %u", dst);
    if (sel == DATA_TIMESTAMP) {
        if (!p->cb.timestamp)
            return rl_orbis_pm4_fail(p, k, "RELEASE_MEM timestamp with no clock");
        value = p->cb.timestamp(p->cb.user);
    }
    size_t n = sel == DATA_32 ? 4 : sel == DATA_64 || sel == DATA_TIMESTAMP ? 8 : 0;
    if (sel != DATA_DISCARD && !n)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM with data select %u", sel);
    if (n && addr % n)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM writes %zu bytes at %#" PRIx64 ", which is not %zu-byte aligned", n, addr, n);
    if (n && !(p->worker ? rl_orbis_pm4_release_label(p, addr, &value, n) : rl_shadow_write(p, SH_LABEL, addr, &value, n)))
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM writes %zu bytes at %#" PRIx64 ", which is not mapped", n, addr);
    if (interrupt && !p->cb.interrupt(p->cb.user, p, addr, value))
        return rl_orbis_pm4_fail(p, k, "the RELEASE_MEM interrupt failed");
    if (p->wait_check.enabled && n && !done) {
        p->wait_check.label = addr;
        p->wait_check.value = value;
        p->wait_check.mask = n == 4 ? UINT32_MAX : UINT64_MAX;
    }
    return true;
}

static bool check_acquire_mem(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    const uint32_t *b = k->body;
    if (k->header & 255)
        return rl_orbis_pm4_fail(p, k, "ACQUIRE_MEM header control %#x", k->header & 255);
    if (b[0] & ~0x86000000u)
        return rl_orbis_pm4_fail(p, k, "ACQUIRE_MEM unsupported COHER_CNTL %#x", b[0]);
    if (b[5] > UINT16_MAX)
        return rl_orbis_pm4_fail(p, k, "ACQUIRE_MEM reserved poll bits");
    uint32_t gcr = b[6];
    unsigned gli = gcr & 3, gl1 = (gcr >> 2) & 3, gl2 = (gcr >> 11) & 3, seq = (gcr >> 16) & 3;
    if ((gcr & ~0x3dbffu) || gl1 == 1 || seq == 3)
        return rl_orbis_pm4_fail(p, k, "ACQUIRE_MEM unsupported GCR_CNTL %#x", gcr);
    uint64_t blocks = (uint64_t)b[2] << 32 | b[1], page = (uint64_t)b[4] << 32 | b[3];
    bool range = gli >= 2 || gl1 >= 2 || (gl2 >= 2 && (gcr & 0xc000));
    if (b[2] > 255 || b[4] > 255 || blocks > (UINT64_C(1) << 40) - page || (!blocks && (page || range)))
        return rl_orbis_pm4_fail(p, k, "ACQUIRE_MEM unsupported 48-bit range");
    return true;
}

static bool acquire_mem(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    rl_shadow_stop(SH_ACQUIRE);
    if (k->count != ACQUIRE_MEM_BODY)
        return rl_orbis_pm4_fail(p, k, "ACQUIRE_MEM with %" PRIu32 " dwords, want %u", k->count, ACQUIRE_MEM_BODY);
    if (p->mec_end)
        return true;
    const uint32_t *w = k->body;
    const uint64_t limit = UINT64_C(1) << 48;
    const uint64_t len = ((uint64_t)w[2] << 40) | ((uint64_t)w[1] << 8);
    const uint64_t addr = ((uint64_t)w[4] << 40) | ((uint64_t)w[3] << 8);
    const bool zero = !(w[0] | w[1] | w[2] | w[3] | w[4] | w[5]) && !(w[6] & ~0x1000u);
    const bool measured_full = !(w[1] | w[2] | w[3] | w[4]) &&
        ((w[0] == 0x80000000u && (w[6] == 0x203a0 || w[6] == 0x20380 || w[6] == 0x2c280)) ||
         (!w[0] && w[6] == 0x2c380));
    const bool measured_range = w[2] <= UINT8_MAX && w[4] <= UINT8_MAX && addr && len && len <= limit - addr &&
        ((!w[6] && (w[0] == 0x82000000u || (w[0] == 0x84000000u && addr == 256 && len == limit - 512))) ||
         (w[0] == 0x80000000u && w[6] == 0x9000) || (!w[0] && w[6] == 0x2d388));
    if (k->header == 0xc0065800u && (zero || (w[5] == 25 && (measured_full || measured_range))))
        return true;
    if (!rl_orbis_local_control("sceAgcDcbAcquireMem") &&
        (w[0] || !rl_orbis_local_control("sceAgcAcbAcquireMem")))
        return check_acquire_mem(p, k);
    const uint64_t all = limit - 256;
    const bool full = (!addr && (!len || len == all)) || ((w[0] & 0x04004000u) && addr == 256 && len == all - 256);
    const char *why = rl_orbis_gcr_error(w[6], false, full);
    if ((k->header & 255) || (w[0] & ~0x86007fc0u))
        why = "unsupported engine or CB/DB control";
    else if (w[5] > UINT16_MAX)
        why = "reserved poll interval bits";
    else if (w[2] > UINT8_MAX || w[4] > UINT8_MAX || len > limit - addr || (!full && !len))
        why = "invalid range";
    if (why)
        return rl_orbis_pm4_fail(p, k, "ACQUIRE_MEM GCR=0x%x range=%s %s", w[6], full ? "full" : "finite", why);
    if ((w[6] || (w[0] & 0x06007fc0u)) &&
        (!p->cb.acquire_range || !p->cb.acquire_range(full ? 0 : addr, full ? 0 : len)))
        return rl_orbis_pm4_fail(p, k, "ACQUIRE_MEM GCR=0x%x range=%s synchronization failed", w[6], full ? "full" : "finite");
    return true;
}

/** @brief Navi ME: both cache policy bits are defined (AMD PAL PM4_ME_WRITE_DATA). */
static bool write_data(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    return rl_orbis_pm4_write_data(p, k, (15u << 8) | (1u << 16) | (1u << 20) | (3u << 25));
}

/** @brief Direct ME draws only. Register fields follow Mesa gfx10.json
 * (MIT, facts only); sid.h and radv_cmd_buffer.c specify NUM_INSTANCES. */
static bool num_instances(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count != 1 || (k->header & 0xFF))
        return rl_orbis_pm4_fail(p, k, "NUM_INSTANCES with %" PRIu32 " dwords and control %#x", k->count, k->header & 0xFF);
    return rl_orbis_pm4_set(p, RL_PM4_UCONFIG, 0xC24D, k->body, 1);
}

/** @brief Mesa d31140da radv_dgc.c: binding an index buffer sets its
 * byte address and maximum index count, not the SET_BASE argument pointer. */
static bool index_state(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->opcode == 0x26) {
        if (k->count != 2 || (k->header & 0xFF) || k->body[1] >> 16)
            return rl_orbis_pm4_fail(p, k, "unsupported INDEX_BASE length, control or INDEX_BASE_HI");
        p->index_base = ((uint64_t)k->body[1] << 32) | k->body[0];
        p->have_index_base = true;
    } else {
        if (k->count != 1 || (k->header & 0xFF))
            return rl_orbis_pm4_fail(p, k, "unsupported INDEX_BUFFER_SIZE length or control");
        p->index_size = k->body[0];
        p->have_index_size = true;
    }
    return true;
}

/** @brief Mesa ac_cmdbuf_cp.c: PFP waits for prior ME commands. The
 * synchronous walker completes each handler before fetching the next header. */
static bool pfp_sync_me(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    rl_shadow_stop(SH_SYNC);
    if (k->count != 1 || (k->header & 0xFF) || k->body[0])
        return rl_orbis_pm4_fail(p, k, "unsupported PFP_SYNC_ME length, control or payload");
    return true;
}

static bool unsupported_context_state(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    return rl_orbis_pm4_fail(p, k, "unsupported %s", k->opcode == 0x12 ? "CLEAR_STATE" : "CONTEXT_CONTROL");
}

/** @brief LOAD_*_REG_INDEX opcodes from AMD PAL c5e80007,
 * gfx9_plus_merged_pm4_it_opcodes.h:101-102,138 (MIT, facts only).
 * The PFP packet declarations and gfx9CmdUtil.cpp:3136-3147 specify
 * address mode, offset-and-data records, and count in register pairs.
 */
static bool load_indirect_register_pairs(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    rl_orbis_pm4_space space = k->opcode == 0x63 ? RL_PM4_SH : k->opcode == 0x64 ? RL_PM4_UCONFIG : RL_PM4_CONTEXT;
    const char *name = space == RL_PM4_SH ? "LOAD_SH_REG_INDEX" : space == RL_PM4_UCONFIG ? "LOAD_UCONFIG_REG_INDEX" : "LOAD_CONTEXT_REG_INDEX";
    if (k->count != 4 || (k->header & 0xff))
        return rl_orbis_pm4_fail(p, k, "%s with unsupported packet length or header control", name);
    if ((k->body[0] & 3u) || k->body[1] > 0xffffu || k->body[2] != 0x80000000u || k->body[3] > 0x3fffu)
        return rl_orbis_pm4_fail(p, k, "%s requires direct 48-bit address and offset/value pairs", name);
    unsigned count = k->body[3];
    if (!count)
        return true;
    uint64_t addr = ((uint64_t)k->body[1] << 32) | k->body[0];
    size_t bytes = (size_t)count * 2 * sizeof(uint32_t);
    if (!addr || addr > (UINT64_C(1) << 48) - bytes)
        return rl_orbis_pm4_fail(p, k, "%s invalid register-pair address", name);
    uint32_t *pairs = malloc(bytes);
    if (!pairs)
        return rl_orbis_pm4_fail(p, k, "%s cannot allocate register pairs", name);
    uint64_t before = p->fast_writer.epoch ? rl_fast_writer_watch(p->fast_writer.epoch, addr, 2 * count) : 0;
    if (!rl_shadow_read(p, SH_REGISTER, addr, pairs, bytes)) {
        free(pairs);
        return rl_orbis_pm4_fail(p, k, "%s unreadable register-pair memory", name);
    }
    rl_orbis_pm4_range range = p->profile->ranges[space];
    for (unsigned i = 0; i < count; ++i) {
        uint32_t offset = pairs[2 * i];
        if (offset >= range.count) {
            free(pairs);
            return rl_orbis_pm4_fail(p, k, "%s invalid register offset %#x", name, offset);
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        uint32_t offset = pairs[2 * i];
        rl_orbis_pm4_set(p, space, range.first + offset, pairs + 2 * i + 1, 1);
        if (p->fast_writer.epoch && space == RL_PM4_SH)
            rl_fast_writer_table(p, range.first + offset, k->addr, addr + 8 * i + 4, before);
        if (p->launch_writers && space == RL_PM4_SH && offset >= 0x240 && offset < 0x260)
            p->launch_writers[offset - 0x240] = addr + 8 * i + 4;
        if (space == RL_PM4_UCONFIG && offset == 0x243)
            p->index_type_invalid = false;
    }
    free(pairs);
    return true;
}

unsigned rl_orbis_gfx10_event_index(uint64_t type)
{
    switch (type) {
    case 0x15: case 0x38: case 0x39: return 1;
    case 0x1e: return 2;
    case 1: case 2: case 3: case 0x20: return 3;
    case 0x7: case 0xf: case 0x10: return 4;
    default: return 0;
    }
}

/** @brief Synchronous draws have already committed CB/DB data. There
 * are no metadata caches, pending batches, trace streams or counters.
 * Never satisfy a sample, timestamp or release with this ordering point. */
bool rl_orbis_gfx10_simple_event(uint64_t type)
{
    switch (type) {
    case 0x06: case 0x07: case 0x08: case 0x0a: case 0x0d: case 0x0e: case 0x0f:
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x16: case 0x17: case 0x18:
    case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1f: case 0x21:
    case 0x24: case 0x2a: case 0x2c: case 0x2e: case 0x31: case 0x32: case 0x33:
    case 0x34: case 0x35: case 0x36: case 0x37: case 0x3a: case 0x3c: case 0x3d: case 0x3e:
        return true;
    default:
        return false;
    }
}

/** @brief Mesa gfx103.json, ac_cmdbuf.h and ac_barrier.c: VGT_FLUSH
 * and DB/CB metadata flushes use index 0, CS/VS/PS_PARTIAL_FLUSH use 4.
 * BREAK_BATCH (Mesa radv_cmd_buffer.c) also uses index 0. Neither batches
 * nor attachment metadata caches persist between draws. Draw and dispatch wait
 * for their Vulkan fences and commit guest writes before returning. */
static bool event_write(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    rl_shadow_stop(SH_EVENT);
    uint32_t word = k->body[0];
    if (k->count == 1 && !(k->header & 0xFF) &&
        (word == 0xE || word == 0x24 || word == 0x2C || word == 0x2E ||
         word == 0x407 || word == 0x40F || word == 0x410))
        return true;
    const uint32_t type = word & 63;
    if (k->count == 1 && !(k->header & 255) && rl_orbis_gfx10_simple_event(type) &&
        word == (type | (rl_orbis_gfx10_event_index(type) << 8)) &&
        (rl_orbis_local_control("sceAgcDcbEventWrite") || rl_orbis_local_control("sceAgcAcbEventWrite")))
        return true;
    return rl_orbis_pm4_fail(p, k, "unsupported EVENT_WRITE type=%u index=%u length=%u control=%#x payload=%#x",
                             word & 63, (word >> 8) & 15, k->count, k->header & 0xFF, word & ~0xF3Fu);
}

static bool indirect_record(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    const bool indexed = k->opcode == 0x25;
    uint32_t args[5];
    size_t bytes = indexed ? sizeof args : 4 * sizeof *args;
    uint64_t base = p->base[1];
    if (!base || (base & 3) || base > (UINT64_C(1) << 48) - k->body[0] - bytes || !rl_shadow_read(p, SH_INDIRECT, base + k->body[0], args, bytes))
        return rl_orbis_pm4_fail(p, k, "indirect draw missing SET_BASE or unreadable arguments");
    if (args[indexed ? 3 : 2] || args[indexed ? 4 : 3])
        return rl_orbis_pm4_fail(p, k, "indirect draw requires zero base vertex and first instance");
    if (!args[0] || !args[1])
        return true;
    rl_orbis_pm4_draw d = { .addr = k->addr, .opcode = indexed ? RL_PM4_DRAW_INDEX_OFFSET_2 : RL_PM4_DRAW_INDEX_AUTO,
        .index_max = indexed ? p->index_size : 0, .index_addr = indexed ? p->index_base : 0, .count = args[0],
        .instances = args[1], .initiator = k->body[3] };
    uint32_t index_body[] = { d.index_max, args[2], args[0], d.initiator };
    rl_orbis_pm4_packet resolved = *k;
    if (indexed)
        resolved.body = index_body;
    return rl_orbis_pm4_emit_draw(p, &resolved, &d);
}

static bool indirect_draw(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    const bool indexed = k->opcode == 0x25;
    const char *name = indexed ? "sceAgcDcbDrawIndexIndirect" : "sceAgcDcbDrawIndirect";
    if (!rl_orbis_local_control(name))
        return rl_orbis_pm4_fail(p, k, "opcode %#" PRIx32 " in profile %s", k->opcode, p->profile->name);
    if (k->count != 4 || (k->header & 255) || (k->body[0] & 3) || k->body[1] != 0x280 ||
        k->body[2] != 0x280 || k->body[3] != (indexed ? 0u : 2u))
        return rl_orbis_pm4_fail(p, k, "unsupported indirect draw control or register patch");
    return indirect_record(p, k);
}

static bool indirect_multi(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    const bool indexed = k->opcode == 0x38;
    const char *name = indexed ? "sceAgcDcbDrawIndexIndirectMulti" : "sceAgcDcbDrawIndirectMulti";
    if (!p->ordered_memory || !rl_orbis_local_control(name))
        return rl_orbis_pm4_fail(p, k, "indirect multi requires ordered memory and %s opt-in", name);
    const uint32_t *w = k->body;
    if (k->count != 9 || (k->header & 255) || (w[0] & 3) || w[1] != 0x280 || w[2] != 0x280 ||
        (w[3] & ~0x40000000u) != 0x280 || w[4] > 65536 || (w[5] & 3) || w[6] > UINT16_MAX ||
        (w[7] & 3) || (w[4] > 1 && w[7] < (indexed ? 20u : 16u)) || w[8] != (indexed ? 0u : 2u))
        return rl_orbis_pm4_fail(p, k, "unsupported indirect multi layout, limit or stride");
    uint32_t count = w[4];
    uint64_t counter = (uint64_t)w[6] << 32 | w[5];
    if ((w[3] >> 30) != (counter != 0))
        return rl_orbis_pm4_fail(p, k, "inconsistent indirect multi count address");
    if (count && counter) {
        uint32_t loaded;
        if (!rl_shadow_read(p, SH_INDIRECT, counter, &loaded, sizeof loaded))
            return rl_orbis_pm4_fail(p, k, "unreadable indirect multi count");
        if (loaded < count)
            count = loaded;
    }
    if (count && (uint64_t)(count - 1) * w[7] + w[0] > UINT32_MAX)
        return rl_orbis_pm4_fail(p, k, "indirect multi record offset overflow");
    uint32_t args[] = { w[0], w[1], w[2], w[8] };
    rl_orbis_pm4_packet record = { .addr = k->addr, .header = indexed ? 0xc0032500 : 0xc0032400,
        .opcode = indexed ? 0x25 : 0x24, .count = 4, .body = args };
    const unsigned stride = w[7];
    for (uint32_t i = 0; i < count; ++i) {
        if (!indirect_record(p, &record))
            return false;
        args[0] += stride;
    }
    return true;
}

static bool decode_draw(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    bool offset = k->opcode == RL_PM4_DRAW_INDEX_OFFSET_2;
    bool indexed = k->opcode != RL_PM4_DRAW_INDEX_AUTO;
    const char *name = offset ? "DRAW_INDEX_OFFSET_2" : indexed ? "DRAW_INDEX_2" : "DRAW_INDEX_AUTO";
    if (k->count != (offset ? 4u : indexed ? 5u : 2u))
        return rl_orbis_pm4_fail(p, k, "%s with %" PRIu32 " dwords", name, k->count);
    if (k->header & 0xFF)
        rl_orbis_pm4_fail(p, k, "%s unsupported %s", name, k->predicate ? "predicate" : k->compute ? "shader type" : "header control");
    uint32_t init = k->body[k->count - 1];
    if ((init & 3) != (indexed ? 0u : 2u))
        rl_orbis_pm4_fail(p, k, "%s VGT_DRAW_INITIATOR.SOURCE_SELECT %u", name, init & 3);
    if (init & 0xCu)
        rl_orbis_pm4_fail(p, k, "unsupported VGT_DRAW_INITIATOR.MAJOR_MODE %#x", init);
    if (init & 0x10u)
        rl_orbis_pm4_fail(p, k, "unsupported VGT_DRAW_INITIATOR.SPRITE_EN_R6XX %#x", init);
    if (init & 0x20u)
        rl_orbis_pm4_fail(p, k, "unsupported VGT_DRAW_INITIATOR.NOT_EOP %#x", init);
    if (init & 0x40u)
        rl_orbis_pm4_fail(p, k, "unsupported VGT_DRAW_INITIATOR.USE_OPAQUE %#x", init);
    if (init & 0xE0000000u)
        rl_orbis_pm4_fail(p, k, "unsupported VGT_DRAW_INITIATOR.REG_RT_INDEX %#x", init);
    if (init & ~0xE000007Fu)
        rl_orbis_pm4_fail(p, k, "unsupported VGT_DRAW_INITIATOR.reserved %#x", init);
    if (!indexed)
        return rl_orbis_pm4_draw_index_auto(p, k);
    if (offset) {
        rl_orbis_pm4_draw d = { .addr = k->addr, .opcode = k->opcode, .index_max = k->body[0],
                                .index_addr = p->index_base, .count = k->body[2], .initiator = init };
        return rl_orbis_pm4_emit_draw(p, k, &d);
    }
    if (k->body[2] >> 16)
        rl_orbis_pm4_fail(p, k, "DRAW_INDEX_2 unsupported INDEX_BASE_HI");
    if (k->body[3] > k->body[0])
        rl_orbis_pm4_fail(p, k, "DRAW_INDEX_2 count %u exceeds MAX_SIZE %u", k->body[3], k->body[0]);
    return rl_orbis_pm4_draw_index_2(p, k);
}

/** @brief Mesa gfx103.json. The register file persists across submissions;
 * never infer a write from the zero-initialized value. */
static bool reported(rl_orbis_pm4 *p, uint32_t reg, const char *name)
{
    rl_orbis_pm4_space space = reg < 0xC000 ? RL_PM4_CONTEXT : RL_PM4_UCONFIG;
    if (!p->written[space][reg - p->profile->ranges[space].first]) {
        rl_orbis_pm4_detail(p, "%s=unset", name);
        return false;
    }
    rl_orbis_pm4_detail(p, "%s=0x%08x written", name, rl_orbis_pm4_reg(p, reg));
    return true;
}

/** @brief Mesa src/amd/registers/gfx103.json: VGT_INDEX_TYPE.DISABLE_INSTANCE_PACKING
 * cannot affect a draw with no second instance. Preserve the raw register for later draws. */
static uint32_t draw_index_type(const rl_orbis_pm4 *p, uint32_t instances)
{
    uint32_t type = rl_orbis_pm4_reg(p, 0xC243);
    return instances == 1 && type >= 0x4000 && type <= 0x4002 ? type & 3u : type;
}

static void subgroup(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (reported(p, 0xA2D5, "VGT_SHADER_STAGES_EN")) {
        uint32_t stages = rl_orbis_pm4_reg(p, 0xA2D5);
        rl_orbis_pm4_detail(p, "GS_W32_EN=%u wave_size=%u PRIMGEN_PASSTHRU_EN=%u PRIMGEN_PASSTHRU_NO_MSG=%u",
                            (stages >> 22) & 1, stages & (1u << 22) ? 32 : 64, (stages >> 25) & 1, (stages >> 26) & 1);
    }
    if (reported(p, 0xC25B, "GE_CNTL")) {
        uint32_t ge = rl_orbis_pm4_reg(p, 0xC25B);
        rl_orbis_pm4_detail(p, "VERT_GRP_SIZE=%u PRIM_GRP_SIZE=%u high=%#x BREAK_WAVE_AT_EOI=%u PACKET_TO_ONE_PA=%u",
                            (ge >> 9) & 511, ge & 511, ge >> 18, (ge >> 18) & 1, (ge >> 19) & 1);
    }
    if (reported(p, 0xA1FF, "GE_MAX_OUTPUT_PER_SUBGROUP"))
        rl_orbis_pm4_detail(p, "MAX_VERTS_PER_SUBGROUP=%u", rl_orbis_pm4_reg(p, 0xA1FF) & 1023);
    if (reported(p, 0xA291, "VGT_GS_ONCHIP_CNTL")) {
        uint32_t onchip = rl_orbis_pm4_reg(p, 0xA291);
        rl_orbis_pm4_detail(p, "ES_VERTS_PER_SUBGRP=%u GS_PRIMS_PER_SUBGRP=%u GS_INST_PRIMS_IN_SUBGRP=%u",
                            onchip & 2047, (onchip >> 11) & 2047, onchip >> 22);
    }
    reported(p, 0xA2A5, "VGT_MULTI_PRIM_IB_RESET_EN");
    reported(p, 0xC24B, "GE_MULTI_PRIM_IB_RESET_EN");
    reported(p, 0xA103, "VGT_MULTI_PRIM_IB_RESET_INDX");
    reported(p, 0xC263, "GE_VRS_RATE");
    reported(p, 0xC260, "GE_PC_ALLOC");
    reported(p, 0xC24A, "GE_INDX_OFFSET");
    reported(p, 0xA102, "VGT_INDX_OFFSET");
    if (reported(p, 0xC242, "VGT_PRIMITIVE_TYPE"))
        rl_orbis_pm4_detail(p, "topology=%u", rl_orbis_pm4_reg(p, 0xC242));
    if (reported(p, 0xC24D, "VGT_NUM_INSTANCES"))
        rl_orbis_pm4_detail(p, "instances=%u", rl_orbis_pm4_reg(p, 0xC24D));
    bool automatic = k->opcode == RL_PM4_DRAW_INDEX_AUTO;
    bool set = reported(p, 0xC243, "VGT_INDEX_TYPE");
    uint32_t type = draw_index_type(p, rl_orbis_pm4_reg(p, 0xC24D));
    const char *width = automatic ? "AUTO" : !set ? "unset" : p->index_type_invalid || type > 2 ? "invalid" :
                        type == 0 ? "16" : type == 1 ? "32" : "8";
    rl_orbis_pm4_detail(p, "indexed=%u index_width=%s", !automatic, width);
    unsigned count = automatic ? 2 : k->opcode == RL_PM4_DRAW_INDEX_2 ? 5 : 4;
    if (k->count == count)
        rl_orbis_pm4_detail(p, "index_count=%u", k->body[count - 2]);
}

static bool direct_draw(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (decode_draw(p, k))
        return true;
    uint32_t z = rl_orbis_pm4_reg(p, 0xA010), ctrl = rl_orbis_pm4_reg(p, 0xA200);
    subgroup(p, k);
    rl_orbis_pm4_detail(p, "depth.format=%u tiling=%u test=%u write=%u compare=%u stencil=%u",
                      z & 3, (z >> 4) & 31, (ctrl >> 1) & 1, (ctrl >> 2) & 1, (ctrl >> 4) & 7, ctrl & 1);
    for (unsigned i = 0; i < 8; i++) {
        uint32_t mask = (rl_orbis_pm4_reg(p, 0xA08E) >> (4 * i)) & 15;
        if (i && !mask)
            continue;
        uint32_t info = rl_orbis_pm4_reg(p, 0xA31C + 15 * i), b = rl_orbis_pm4_reg(p, 0xA1E0 + i);
        uint32_t alpha = b & (1u << 29) ? b >> 16 : b;
        rl_orbis_pm4_detail(p, "target%u.format=%u tiling=%u type=%u mask=%u", i, (info >> 2) & 31,
                          (rl_orbis_pm4_reg(p, 0xA3B8 + i) >> 14) & 31, (info >> 8) & 7, mask);
        rl_orbis_pm4_detail(p, "blend%u.enable=%u rgb_src=%u rgb_dst=%u rgb_op=%u alpha_src=%u alpha_dst=%u alpha_op=%u",
                          i, (b >> 30) & 1, b & 31, (b >> 8) & 31, (b >> 5) & 7,
                          alpha & 31, (alpha >> 8) & 31, (alpha >> 5) & 7);
    }
    return false;
}

/** @brief Mesa ac_cmdbuf.h and radv_cmd_buffer.c: the indexed packet
 * selects the primitive and index type paths with indices 1 and 2. */
static bool uconfig(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    uint32_t offset = k->body[0];
    if (k->opcode == 0x7A && (k->count != 2 || (offset != 0x10000242 && offset != 0x20000243)))
        return rl_orbis_pm4_fail(p, k, "unsupported SET_UCONFIG_REG_INDEX %#x with %u dwords", offset, k->count);
    if (k->opcode == RL_PM4_SET_UCONFIG_REG && offset >> 16)
        return rl_orbis_pm4_fail(p, k, "unsupported SET_UCONFIG_REG offset %#x", offset);
    if (k->header & 0xFF)
        return rl_orbis_pm4_fail(p, k, "unsupported SET_UCONFIG_REG control %#x", k->header & 0xFF);
    if (!rl_orbis_pm4_set_uconfig_reg(p, k))
        return false;
    offset &= 0xFFFF;
    if (offset <= 0x243 && 0x243 - offset < k->count - 1)
        p->index_type_invalid = false;
    return true;
}

/** @brief Invert the viewport transform documented by Mesa RADV's
 * radv_get_viewport_xform. Reject nonfinite inputs and derived bounds. */
static void viewport(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_raster *r, unsigned vp)
{
    uint32_t vte = rl_orbis_pm4_reg(p, 0xA206);
    if (!vte)
        return;
    if ((vte & ~0x400u) != 0x3F)
        rl_orbis_pm4_fail(p, k, "unsupported PA_CL_VTE_CNTL %#x", vte);
    r->viewport_enabled = true;
    r->w0_format = (vte & 0x400) != 0;
    static const char *const field[] = { "XSCALE", "XOFFSET", "YSCALE", "YOFFSET", "ZSCALE", "ZOFFSET" };
    float v[6];
    for (unsigned i = 0; i < 6; i++) {
        uint32_t bits = rl_orbis_pm4_reg(p, 0xA10F + vp * 6 + i);
        memcpy(&v[i], &bits, sizeof bits);
        if (!isfinite(v[i]))
            rl_orbis_pm4_fail(p, k, "nonfinite PA_CL_VPORT_%s", field[i]);
    }
    r->x = v[1] - v[0];
    r->y = v[3] - v[2];
    r->width = v[0] * 2;
    r->height = v[2] * 2;
    r->min_depth = r->dx_clip ? v[5] : v[5] - v[4];
    r->max_depth = v[5] + v[4];
    if (!isfinite(r->x) || !isfinite(r->y) || !isfinite(r->width) || !isfinite(r->height) ||
        !isfinite(r->min_depth) || !isfinite(r->max_depth))
        rl_orbis_pm4_fail(p, k, "PA_CL_VPORT transform overflow");
}

static uint32_t scissor_edge(uint32_t word, int32_t offset)
{
    int32_t edge = (int32_t)(word & 0x7FFF) + offset;
    return edge < 0 ? 0 : (uint32_t)edge;
}

static void window_scissor(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint32_t *tl, uint32_t *br)
{
    const uint8_t *written = p->written[RL_PM4_CONTEXT];
    unsigned first = p->profile->ranges[RL_PM4_CONTEXT].first;
    bool need_tl = !written[0xA081 - first], need_br = !written[0xA082 - first];
    if (!need_tl && !need_br)
        return;
    if (!rl_orbis_local_control("window-scissor")) {
        if (need_tl)
            rl_orbis_pm4_fail(p, k, "unwritten PA_SC_WINDOW_SCISSOR_TL");
        if (need_br)
            rl_orbis_pm4_fail(p, k, "unwritten PA_SC_WINDOW_SCISSOR_BR");
        return;
    }
    static atomic_flag logged = ATOMIC_FLAG_INIT;
    if (!atomic_flag_test_and_set_explicit(&logged, memory_order_relaxed))
        rl_log(RL_LOG_WARN, "orbis-gfx10", "window-scissor: assuming AGC defaults for unwritten window edges");
    if (need_tl)
        *tl = 0x80000000u;
    if (need_br)
        *br = 0x40004000u;
}

static void scissor(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_raster *r, unsigned vp)
{
    uint32_t mode = rl_orbis_pm4_reg(p, 0xA292);
    if (mode & 16)
        rl_orbis_pm4_fail(p, k, "unsupported PA_SC_MODE_CNTL_0[4]");
    if (mode & 1)
        rl_orbis_pm4_fail(p, k, "unsupported PA_SC_MODE_CNTL_0.MSAA_ENABLE");
    /** @brief Mesa d31140da radv_cmd_buffer.c:14064 enables ALTERNATE_RBS_PER_TILE
     * on GFX9+ independent of coverage. Vulkan selects the host render backend. */
    if (mode & ~0x22u)
        rl_orbis_pm4_fail(p, k, "unsupported PA_SC_MODE_CNTL_0 %#x", mode);
    /** @brief Mesa d31140da gfx103.json: SCREEN is absolute. WINDOW,
     * GENERIC and VPORT share TL.WINDOW_OFFSET_DISABLE. Offset the two
     * corners before intersection; Vulkan scissors cannot begin below zero. */
    uint32_t window = rl_orbis_pm4_reg(p, 0xA080);
    int32_t dx = (int16_t)window, dy = (int16_t)(window >> 16);
    if (rl_orbis_pm4_reg(p, 0xA205) & 0x10000u) {
        if (!r->viewport_enabled)
            rl_orbis_pm4_fail(p, k, "unsupported PA_SU_SC_MODE_CNTL.VTX_WINDOW_OFFSET_ENABLE without viewport");
        r->x += (float)dx;
        r->y += (float)dy;
    }
    const uint32_t regs[] = { 0xA00C, 0xA081, 0xA090, 0xA094 + vp * 2 };
    const char *const names[] = { "SCREEN", "WINDOW", "GENERIC", "VPORT" };
    r->right = r->bottom = UINT32_MAX;
    for (unsigned i = 0; i < (mode & 2 ? 4u : 3u); i++) {
        uint32_t tl = rl_orbis_pm4_reg(p, regs[i]), br = rl_orbis_pm4_reg(p, regs[i] + 1);
        if (regs[i] == 0xA081)
            window_scissor(p, k, &tl, &br);
        if ((tl & (i ? 0x8000u : 0x80008000u)) || (br & 0x80008000u))
            rl_orbis_pm4_fail(p, k, "unsupported PA_SC_%s_SCISSOR coordinates", names[i]);
        bool relative = i && !(tl & 0x80000000u);
        int32_t ox = relative ? dx : 0, oy = relative ? dy : 0;
        uint32_t x = scissor_edge(tl, ox), y = scissor_edge(tl >> 16, oy);
        uint32_t end_x = scissor_edge(br, ox), end_y = scissor_edge(br >> 16, oy);
        if (x > r->left)
            r->left = x;
        if (y > r->top)
            r->top = y;
        if (end_x < r->right)
            r->right = end_x;
        if (end_y < r->bottom)
            r->bottom = end_y;
    }
    if (r->left > r->right)
        r->right = r->left;
    if (r->top > r->bottom)
        r->bottom = r->top;
}

/** @brief Mesa gfx103.json and radv_emit_raster_state: POLY_MODE zero ignores
 * both PTYPEs. Both X_DRAW_TRIANGLES with KEEP_TOGETHER also rasterize solid. */
uint32_t rl_orbis_gfx10_polygon_mode(const rl_orbis_pm4 *p, rl_orbis_primitive primitive)
{
    uint32_t mode = rl_orbis_pm4_reg(p, 0xA205);
    if ((mode & 0x10007F8u) == 0x1000248u && primitive >= RL_ORBIS_PRIM_TRIANGLES &&
        primitive <= RL_ORBIS_PRIM_RECTANGLES)
        mode &= ~0x10007F8u;
    return mode;
}

/** @brief Mesa d31140da radv_cmd_buffer.c:4653-4696,13715-13719.
 * The Vulkan bias pair applies to both faces. A depth-only offset cannot
 * affect XY coverage. Do not infer shader-visible Z from depth copyback. */
const char *rl_orbis_gfx10_polygon(const rl_orbis_pm4 *p, uint32_t mode, rl_orbis_raster *r)
{
    r->wireframe = (mode & 0x10007F8u) == 0x1000128u;
    if (!r->wireframe && (mode & 0x18u))
        return "unsupported PA_SU_SC_MODE_CNTL.POLY_MODE";
    r->bias_slope = r->bias_constant = 0;
    if (!(mode & 0x3800u))
        return NULL;
    if (mode & 0x2000u)
        return "unsupported PA_SU_SC_MODE_CNTL.POLY_OFFSET_PARA_ENABLE";
    if (r->wireframe)
        return "unsupported wireframe POLY_OFFSET";
    if ((mode & 0x1800u) != 0x1800u)
        return "unsupported POLY_OFFSET face enables";
    for (unsigned reg = 0xA2E0; reg <= 0xA2E3; reg++)
        if (!p->written[RL_PM4_CONTEXT][reg - p->profile->ranges[RL_PM4_CONTEXT].first])
            return "PA_SU_POLY_OFFSET unwritten factors";
    uint32_t slope = rl_orbis_pm4_reg(p, 0xA2E0), constant = rl_orbis_pm4_reg(p, 0xA2E1);
    if (slope != rl_orbis_pm4_reg(p, 0xA2E2) || constant != rl_orbis_pm4_reg(p, 0xA2E3))
        return "unsupported POLY_OFFSET face factors";
    if (!((slope | constant) & 0x7FFFFFFFu))
        return NULL;
    if (rl_orbis_pm4_reg(p, 0xA1B3) & (1u << 10))
        return "PS position POS_Z depth bias";
    if (!(rl_orbis_pm4_reg(p, 0xA200) & 2))
        return NULL;
    if ((rl_orbis_pm4_reg(p, 0xA010) & 3) != 3)
        return "PA_SU_POLY_OFFSET requires D32";
    if (rl_orbis_pm4_reg(p, 0xA2DE) != 0x1E9)
        return "unsupported PA_SU_POLY_OFFSET_DB_FMT_CNTL";
    if (!p->written[RL_PM4_CONTEXT][0xA2DF - p->profile->ranges[RL_PM4_CONTEXT].first] || rl_orbis_pm4_reg(p, 0xA2DF))
        return "unsupported or unwritten PA_SU_POLY_OFFSET_CLAMP";
    memcpy(&r->bias_slope, &slope, sizeof slope);
    memcpy(&r->bias_constant, &constant, sizeof constant);
    if (!isfinite(r->bias_slope) || !isfinite(r->bias_constant))
        return "nonfinite PA_SU_POLY_OFFSET";
    r->bias_slope /= 16;
    return NULL;
}

static void raster(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_raster *r, unsigned vp)
{
    uint32_t mode = rl_orbis_gfx10_polygon_mode(p, (rl_orbis_primitive)rl_orbis_pm4_reg(p, 0xC242));
    uint32_t clip = rl_orbis_pm4_reg(p, 0xA204);
    r->provoking_last = (mode & (1u << 19)) != 0;
    const char *error = rl_orbis_gfx10_polygon(p, mode, r);
    if (error)
        rl_orbis_pm4_fail(p, k, "%s %#x", error, mode);
    if (r->wireframe) {
        if (rl_orbis_pm4_reg(p, 0xA282) != 8)
            rl_orbis_pm4_fail(p, k, "unsupported PA_SU_LINE_CNTL width or control");
        if (rl_orbis_pm4_reg(p, 0xA2F7) != (1u << 11))
            rl_orbis_pm4_fail(p, k, "unsupported PA_SC_LINE_CNTL endcaps or control");
    }
    if (mode & 0x100000u)
        rl_orbis_pm4_fail(p, k, "unsupported PA_SU_SC_MODE_CNTL.PERSP_CORR_DIS %#x", mode);
    if (mode & 0x200000u)
        rl_orbis_pm4_fail(p, k, "unsupported PA_SU_SC_MODE_CNTL.MULTI_PRIM_IB_ENA %#x", mode);
    if (mode & ~(0x393FFFu | (r->wireframe ? 1u << 24 : 0)))
        rl_orbis_pm4_fail(p, k, "unsupported PA_SU_SC_MODE_CNTL.reserved %#x", mode);
    if (clip & 0x3Fu)
        rl_orbis_pm4_fail(p, k, "unsupported PA_CL_CLIP_CNTL.UCP_ENA %#x", clip);
    if (clip & 0x10000u)
        rl_orbis_pm4_fail(p, k, "unsupported PA_CL_CLIP_CNTL.CLIP_DISABLE %#x", clip);
    /** @brief Mesa d31140da radv_emit_raster_state maps DX_RASTERIZATION_KILL
     * directly to rasterizer discard, keeping vertex work active. */
    r->discard = (clip & (1u << 22)) != 0;
    /** @brief Mesa d31140da radv_emit_raster_state sets DX_LINEAR_ATTR_CLIP_ENA
     * for Vulkan clipping. No alternate interpolation mode is needed for bit 24. */
    /** @brief Mesa d31140da radv_cmd_buffer.c:4423,4545-4560,13794.
     * Core depthClamp disables both planes and clamps to the viewport range. */
    r->depth_clamp = (clip & 0xC000000u) == 0xC000000u;
    if ((clip & 0xC000000u) && !r->depth_clamp)
        rl_orbis_pm4_fail(p, k, "unsupported PA_CL_CLIP_CNTL.ZCLIP_DISABLE %#x", clip);
    if (clip & ~0xD49003Fu)
        rl_orbis_pm4_fail(p, k, "unsupported PA_CL_CLIP_CNTL.reserved %#x", clip);
    r->cull_front = (mode & 1) != 0;
    r->cull_back = (mode & 2) != 0;
    r->clockwise = (mode & 4) != 0;
    r->dx_clip = (clip & (1u << 19)) != 0;
    viewport(p, k, r, vp);
    if (r->depth_clamp && (!r->viewport_enabled || !r->dx_clip || r->min_depth != 0 || r->max_depth != 1 ||
        (rl_orbis_pm4_reg(p, 0xA003) & 0x10000) || rl_orbis_pm4_reg(p, 0xA0B4) ||
        rl_orbis_pm4_reg(p, 0xA0B5) != 0x3F800000))
        rl_orbis_pm4_fail(p, k, "ZCLIP_DISABLE requires unit viewport clamp");
    scissor(p, k, r, vp);
}

/** @brief Single-level 2D surfaces. Mesa ac_descriptors.c combines
 * the aligned color base and the pipe/bank XOR in 256-byte units. */
static bool surface(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_attachment *out,
                    uint32_t lo, uint32_t hi, uint32_t w, uint32_t h, uint32_t bpp, uint32_t mode)
{
    if (hi > 255)
        return rl_orbis_pm4_fail(p, k, "attachment BASE_HI outside 48-bit space");
    uint64_t address = ((uint64_t)hi << 40) | ((uint64_t)lo << 8);
    uint32_t pitch = (w * bpp + 255) & ~255u;
    uint32_t rows = h, pipe_bank = 0;
    if (mode) {
        /** @brief Mesa d31140da gfx10addrlib.cpp:2669-2676 permits standard
         * single-sample color. Non-X blocks have no pipe/bank XOR. */
        bool small = mode == RL_ORBIS_4KB_S;
        if (small && (address & 4095))
            return rl_orbis_pm4_fail(p, k, "unsupported color 4KB_S base alignment");
        if (!small) {
            pipe_bank = lo & 255;
            if (pipe_bank & ~0xCFu)
                return rl_orbis_pm4_fail(p, k, "unsupported attachment pipe/bank XOR");
            address &= ~UINT64_C(65535);
        }
        unsigned tile_rows = small ? rl_orbis_gfx10_4kb_s_rows(bpp) : rl_orbis_gfx10_tile_rows(bpp);
        unsigned tile_bytes = (small ? 4096 : 65536) / tile_rows;
        pitch = (w * bpp + tile_bytes - 1) & ~(tile_bytes - 1);
        rows = (h + tile_rows - 1) & ~(tile_rows - 1);
    }
    if ((uint64_t)rows * pitch > (UINT64_C(1) << 48) - address)
        return rl_orbis_pm4_fail(p, k, "attachment address overflow");
    *out = (rl_orbis_attachment){ address, w, h, pitch, bpp, mode, pipe_bank, rows };
    return true;
}

/** @brief Mesa gfx103.json BlendOp, radv_cmd_buffer.c R_028414_CB_BLEND_RED. */
static unsigned constant_mask(unsigned factor, bool alpha)
{
    if (factor == 13 || factor == 14)
        return alpha ? 8 : 7;
    return factor == 19 || factor == 20 ? 8 : 0;
}

static void equation(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, unsigned slot, uint32_t bits, const char *channel,
                     rl_orbis_equation *out)
{
    out->source = bits & 31;
    out->destination = (bits >> 8) & 31;
    out->operation = (bits >> 5) & 7;
    if ((out->operation == 2 || out->operation == 3) && (out->source != 1 || out->destination != 1))
        rl_orbis_pm4_fail(p, k, "unsupported CB_BLEND%u_CONTROL.%s_MIN/MAX factors %u, %u", slot, channel, out->source, out->destination);
    if (out->source > 10 && !constant_mask(out->source, false))
        rl_orbis_pm4_fail(p, k, "unsupported CB_BLEND%u_CONTROL.%s_SRCBLEND %u", slot, channel, out->source);
    if (out->destination > 10 && !constant_mask(out->destination, false))
        rl_orbis_pm4_fail(p, k, "unsupported CB_BLEND%u_CONTROL.%s_DESTBLEND %u", slot, channel, out->destination);
    if (out->operation > 4)
        rl_orbis_pm4_fail(p, k, "unsupported CB_BLEND%u_CONTROL.%s_COMB_FCN %u", slot, channel, out->operation);
}

static void color(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, unsigned i, rl_orbis_color *c)
{
    uint32_t base = 0xA318 + 15 * i, info = rl_orbis_pm4_reg(p, base + 4);
    uint32_t size = rl_orbis_pm4_reg(p, 0xA3B0 + i), attr = rl_orbis_pm4_reg(p, 0xA3B8 + i);
    unsigned type = (info >> 8) & 7, swap = (info >> 11) & 3;
    /** @brief Mesa d31140da ac_descriptors.c:1480-1502 sets BLEND_CLAMP and SIMPLE_FLOAT
     * for UNORM. Accept that exact control pair on non-blended narrow targets. */
    unsigned storage = (info >> 2) & 31;
    bool tiled_keys = i == 0 && (info & (1u << 28)) && attr == 0x4DC6C000 && !(size >> 28) &&
                      !rl_orbis_pm4_reg(p, base + 3) && !rl_orbis_pm4_reg(p, base + 5) &&
                      ((storage >= 1 && storage <= 5) || storage == 11 || storage == 12 || storage == 14 ||
                       rl_orbis_packed_index(info & ~(1u << 28)) != UINT32_MAX);
    if (tiled_keys)
        info &= ~(1u << 28);
    bool alpha = i == 0 && info == 0x9804 && rl_orbis_pm4_reg(p, 0xA1C5) == 4;
    bool narrow = info == (0x28000 | (1 << 2)) || info == (0x28000 | (3 << 2));
    /** @brief Mesa 8e87a503e ac_descriptors.c:1421–1449 sets BLEND_CLAMP by number type,
     * independent of the blend equation. Vulkan UNORM clamps source and result. */
    bool dcc = i == 0 && info == 0x10008028 && attr == 0x4DC6C000 && !(size >> 28) &&
               !rl_orbis_pm4_reg(p, base + 3) && !rl_orbis_pm4_reg(p, base + 5);
    bool unorm = i == 0 && (info == 0x8028 || dcc) &&
                  rl_orbis_pm4_reg(p, 0xA08E) == 15 && rl_orbis_pm4_reg(p, 0xA08F) == 15 &&
                  rl_orbis_pm4_reg(p, 0xA1C5) == 4 && rl_orbis_pm4_reg(p, 0xA202) == 0xCC0010;
    if (!alpha && !narrow && !unorm && (info & (1u << 15)))
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_INFO[15]", i);
    if (info & (1u << 31))
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_INFO[31]", i);
    if (attr & (1u << 31))
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_ATTRIB3[31]", i);
    if ((info & (1u << 28)) && !(dcc && unorm)) {
        uint32_t slices = rl_orbis_pm4_reg(p, base + 3), samples = rl_orbis_pm4_reg(p, base + 5);
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_INFO.DCC_ENABLE layout=%u format=%u type=%u samples=%u layers=%u..%u mip=%u max_mip=%u",
                          i, (attr >> 14) & 31, (info >> 2) & 31, type, 1u << ((samples >> 12) & 7),
                          slices & 8191, (slices >> 13) & 8191, (slices >> 26) & 15, size >> 28);
    }
    /** @brief PAL gfx9ColorTargetView and gfx103.json: normalized CB conversion uses ROUND_BY_HALF. */
    if (type == 0 && (info & (1u << 18)))
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_INFO.ROUND_MODE", i);
    if (info & 0x2000)
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_INFO.FAST_CLEAR", i);
    if (info & 0x4000)
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_INFO.COMPRESSION", i);
    switch (info) {
    case 0x9804: c->format = RL_ORBIS_A8; break;
    case 0x28000 | (1 << 2): c->format = RL_ORBIS_R8; break;
    case 0x28000 | (3 << 2): c->format = RL_ORBIS_RG8; break;
    /** @brief Mesa d31140da gfx103.json:150-174 and ac_shader_util.c:910-942, SWAP_STD. */
    case (7 << 8) | (2 << 2): c->format = RL_ORBIS_R16F; break;
    case (2 << 2): c->format = RL_ORBIS_R16_UNORM; break;
    case (1 << 8) | (2 << 2): c->format = RL_ORBIS_R16_SNORM; break;
    case (7 << 16) | (4 << 8) | (2 << 2): c->format = RL_ORBIS_R16_UINT; break;
    case (7 << 16) | (5 << 8) | (2 << 2): c->format = RL_ORBIS_R16_SINT; break;
    case (7 << 8) | (5 << 2): c->format = RL_ORBIS_RG16F; break;
    case (5 << 2): c->format = RL_ORBIS_RG16_UNORM; break;
    case (1 << 8) | (5 << 2): c->format = RL_ORBIS_RG16_SNORM; break;
    case (7 << 16) | (4 << 8) | (5 << 2): c->format = RL_ORBIS_RG16_UINT; break;
    case (7 << 16) | (5 << 8) | (5 << 2): c->format = RL_ORBIS_RG16_SINT; break;
    case (7 << 8) | (4 << 2): c->format = RL_ORBIS_R32F; break;
    case (7 << 8) | (11 << 2): c->format = RL_ORBIS_RG32F; break;
    case (1 << 11) | (7 << 8) | (11 << 2): c->format = RL_ORBIS_RA32F; break;
    case (7 << 8) | (12 << 2): c->format = RL_ORBIS_RGBA16F; break;
    case (7 << 8) | (14 << 2): c->format = RL_ORBIS_RGBA32F; break;
    case 12 << 2: c->format = RL_ORBIS_RGBA16_UNORM; break;
    case (1 << 8) | (12 << 2): c->format = RL_ORBIS_RGBA16_SNORM; break;
    case (7 << 16) | (4 << 8) | (12 << 2): c->format = RL_ORBIS_RGBA16_UINT; break;
    case (7 << 16) | (5 << 8) | (12 << 2): c->format = RL_ORBIS_RGBA16_SINT; break;
    default:
        if ((info & 0xFF) == (10 << 2) && (type == 0 || type == 6) && swap <= 1 && (unorm || !(info & ~0x21FFFu))) {
            c->format = RL_ORBIS_RGBA8;
            break;
        }
        /** @brief Mesa d31140da radv_formats.c:472-482 disables both signed
         * 2:10:10:10 image types. An attachment bit alone is not a byte proof. */
        if (storage == 9 && (type == 1 || type == 5)) {
            rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_INFO signed 2_10_10_10", i);
            return;
        }
        c->packed_index = rl_orbis_packed_index(info);
        if (c->packed_index == UINT32_MAX) {
            rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_INFO format or control %#x COLOR_FORMAT=%u NUMBER_TYPE=%u COMP_SWAP=%u",
                              i, info, storage, type, swap);
            return;
        }
        c->format = RL_ORBIS_PACKED;
    }
    const rl_orbis_color_info *desc = rl_orbis_color_desc(c);
    unsigned bytes = desc->bytes;
    uint32_t view = rl_orbis_pm4_reg(p, base + 3);
    uint32_t slice = view & 0x1FFF, last = attr & 0x1FFF;
    unsigned end = view >> 13;
    uint32_t out = rl_orbis_pm4_reg(p, 0xA207);
    bool layer = out == 0x01240000 || out == 0x012C0000;
    if (end < slice || end > last || size >> 28 || (end != slice && !layer))
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_VIEW slice or mip", i);
    else
        c->extra_layers = end - slice;
    uint32_t attrib = rl_orbis_pm4_reg(p, base + 5);
    if (attrib & (7u << 12))
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_ATTRIB.NUM_SAMPLES", i);
    if (attrib & (3u << 15))
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_ATTRIB.NUM_FRAGMENTS", i);
    if (attrib & ~(31u << 12))
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_ATTRIB samples or control", i);
    uint32_t mode = (attr >> 14) & 31;
    if (mode && mode != RL_ORBIS_64KB_R_X && mode != RL_ORBIS_4KB_S)
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_ATTRIB3.COLOR_SW_MODE %u", i, (attr >> 14) & 31);
    if (mode && last)
        rl_orbis_pm4_fail(p, k, "unsupported tiled CB_COLOR%u_VIEW slice", i);
    /** @brief Mesa 8e87a503e ac_surface.c:2304–2309, ac_descriptors.c:1523–1527:
     * non-depth targets carry the Z swizzle of the same block even without FMASK storage. */
    unsigned fmask = (attr >> 19) & 31;
    bool rgba_fmask = c->format == RL_ORBIS_RGBA8 && rl_orbis_pm4_reg(p, 0xA08E) == 15 &&
                      (unorm || !(rl_orbis_pm4_reg(p, 0xA1E0) & (1u << 30)));
    if (fmask && (fmask != RL_ORBIS_64KB_Z_X || mode != RL_ORBIS_64KB_R_X || attrib || i || (!alpha && !rgba_fmask && !tiled_keys)))
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_ATTRIB3.FMASK_SW_MODE %u", i, fmask);
    if ((attr & ~0x4CFFDFFFu) != (1u << 24))
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR%u_ATTRIB3 resource %#x", i, attr);
    c->srgb = type == 6;
    c->swap_rb = c->format == RL_ORBIS_RGBA8 && swap == 1;
    if (c->format == RL_ORBIS_RA32F && (c->write_mask & ~9u))
        rl_orbis_pm4_fail(p, k, "unsupported 32_AR CB_TARGET_MASK %#x", c->write_mask);
    uint32_t blend = rl_orbis_pm4_reg(p, 0xA1E0 + i);
    if (blend & 0x8000E000u)
        rl_orbis_pm4_fail(p, k, "unsupported CB_BLEND%u_CONTROL %#x", i, blend);
    c->blend = (blend & (1u << 30)) != 0;
    unsigned channels = desc->export16 ? bytes / 2 : narrow ? bytes : c->format == RL_ORBIS_R32F ? 1 :
                        c->format == RL_ORBIS_RG32F ? 2 : 4;
    /** @brief Mesa d31140da ac_shader_util.c:910-942 selects FP16_ABGR with or without
     * blending for FLOAT. Normalized 16-bit blending needs full-width exports. */
    uint32_t export_type = (rl_orbis_pm4_reg(p, 0xA1C5) >> (4 * i)) & 15;
    if (c->format == RL_ORBIS_PACKED) {
        channels = rl_orbis_packed_views[c->packed_index].channels;
        if (storage == 24 && c->write_mask != 7)
            rl_orbis_pm4_fail(p, k, "unsupported RGB9E5 partial CB_TARGET_MASK");
    }
    bool fp16_blend = c->format == RL_ORBIS_RGBA16F && export_type == 4;
    bool can_blend = alpha || c->format == RL_ORBIS_RGBA8 || fp16_blend;
    if ((!can_blend && c->blend) || (c->write_mask >> channels))
        rl_orbis_pm4_fail(p, k, "unsupported CB_BLEND%u_CONTROL or CB_TARGET_MASK", i);
    if (c->blend) {
        equation(p, k, i, blend, "COLOR", &c->rgb);
        c->alpha = c->rgb;
        if (blend & (1u << 29))
            equation(p, k, i, blend >> 16, "ALPHA", &c->alpha);
        unsigned used = constant_mask(c->rgb.source, false) | constant_mask(c->rgb.destination, false) |
                        constant_mask(c->alpha.source, true) | constant_mask(c->alpha.destination, true);
        static const char *const names[] = { "RED", "GREEN", "BLUE", "ALPHA" };
        for (unsigned j = 0; j < 4; j++) {
            if (!(used & (1u << j)))
                continue;
            uint32_t bits = rl_orbis_pm4_reg(p, 0xA105 + j);
            memcpy(&c->constants[j], &bits, sizeof bits);
            /** @brief radv_cmd_buffer.c:4645 and ac_descriptors.c:1480-1502:
             * float constants are emitted unchanged, with BLEND_CLAMP off for FLOAT. */
            if (!isfinite(c->constants[j]))
                rl_orbis_pm4_fail(p, k, "unsupported nonfinite CB_BLEND_%s", names[j]);
            if (!fp16_blend && (c->constants[j] < 0 || c->constants[j] > 1))
                rl_orbis_pm4_fail(p, k, "unsupported CB_BLEND_%s outside [0,1]", names[j]);
        }
    }
    if (!surface(p, k, &c->image, rl_orbis_pm4_reg(p, base), rl_orbis_pm4_reg(p, 0xA390 + i),
                 1 + ((size >> 14) & 0x3FFF), 1 + (size & 0x3FFF), bytes, mode))
        return;
    uint64_t stride = (uint64_t)c->image.pitch * c->image.storage_rows;
    if (stride * (last + 1) > (UINT64_C(1) << 48) - c->image.address)
        rl_orbis_pm4_fail(p, k, "CB_COLOR%u_VIEW slice address overflow", i);
    c->image.address += stride * slice;
    if ((dcc && unorm) || tiled_keys) {
        /** @brief Mesa 8e87a503e ac_descriptors.c:1497–1506 masks tile XOR to the metadata alignment. */
        uint32_t lo = rl_orbis_pm4_reg(p, 0xA325), hi = rl_orbis_pm4_reg(p, 0xA3A8);
        uint32_t control = rl_orbis_pm4_reg(p, 0xA31E);
        if (control != 0x180028)
            rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR0_DCC_CONTROL %#x", control);
        c->dcc_base = ((uint64_t)hi << 40) | ((uint64_t)(lo & ~15u) << 8);
        c->dcc_bytes = rl_orbis_gfx10_color_keys(c->image.width, c->image.height, bytes);
        if (hi > 255 || !c->dcc_base || (lo & 15) != (c->image.pipe_bank_xor & 15) ||
            c->dcc_base > (UINT64_C(1) << 48) - c->dcc_bytes)
            rl_orbis_pm4_fail(p, k, "invalid CB_COLOR0_DCC_BASE or tile XOR");
    }
}

/** @brief Mesa d31140da ac_descriptors.c:1377 and radv_cmd_buffer.c:4530,4602.
 * A constant POS1.z uses one relative slice and one viewport/scissor pair
 * for the entire draw. Resolve before overlap checks or memory access. */
bool rl_orbis_gfx10_route(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_pm4_draw *d, unsigned layer, unsigned vp)
{
    if (d->depth.test) {
        if (layer > d->depth.extra_layers)
            return rl_orbis_pm4_fail(p, k, "VS layer outside DB_DEPTH_VIEW");
        rl_orbis_attachment *z = &d->depth.image;
        z->address += (uint64_t)z->pitch * z->storage_rows * layer;
        d->depth.extra_layers = 0;
    }
    for (unsigned i = 0; i < 8; i++) {
        rl_orbis_color *c = &d->color[i];
        if (!c->image.bytes_per_pixel)
            continue;
        if (layer > c->extra_layers)
            return rl_orbis_pm4_fail(p, k, "VS layer outside CB_COLOR%u_VIEW", i);
        c->image.address += (uint64_t)c->image.pitch * c->image.storage_rows * layer;
        c->extra_layers = 0;
    }
    if (vp) {
        if (vp > 15 || d->raster.depth_clamp || !d->raster.viewport_enabled)
            return rl_orbis_pm4_fail(p, k, "VS viewport requires enabled unclamped transform");
        const uint8_t *written = p->written[RL_PM4_CONTEXT];
        unsigned first = p->profile->ranges[RL_PM4_CONTEXT].first;
        for (unsigned i = 0; i < 6; i++)
            if (!written[0xA10F + 6 * vp + i - first])
                return rl_orbis_pm4_fail(p, k, "missing viewport transform %u", vp);
        if ((rl_orbis_pm4_reg(p, 0xA292) & 2) &&
            (!written[0xA094 + 2 * vp - first] || !written[0xA095 + 2 * vp - first]))
            return rl_orbis_pm4_fail(p, k, "missing viewport scissor %u", vp);
        d->raster = (rl_orbis_raster){ 0 };
        raster(p, k, &d->raster, vp);
    }
    return !p->error[0];
}

/** @brief Mesa gfx103.json and radv_graphics_state.h: only operations with direct Vulkan semantics. */
static rl_orbis_stencil_face stencil_face(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint32_t ctrl, bool back)
{
    uint32_t ops = rl_orbis_pm4_reg(p, 0xA10B), mask = rl_orbis_pm4_reg(p, 0xA10C + back);
    if (ops >> 24)
        rl_orbis_pm4_fail(p, k, "unsupported DB_STENCIL_CONTROL reserved bits");
    ops >>= back ? 12 : 0;
    for (unsigned i = 0; i < 3; i++) {
        unsigned op = (ops >> (4 * i)) & 15;
        /** @brief Mesa d31140da radv_cmd_buffer.c:13662-13686 sets STENCILOPVAL=1 on both faces.
         * radv_graphics_state.h:164-176 maps Vulkan REPLACE to REPLACE_TEST (3), using
         * STENCILTESTVAL, not the separate operand used by REPLACE_OP (4). */
        if ((op == 5 || op == 6 || op == 8 || op == 9) && (mask >> 24) != 1)
            rl_orbis_pm4_fail(p, k, "unsupported %s for stencil arithmetic", back ?
                              "DB_STENCILREFMASK_BF.STENCILOPVAL_BF" : "DB_STENCILREFMASK.STENCILOPVAL");
        if (op == 2 || op == 4 || op > 9)
            rl_orbis_pm4_fail(p, k, "unsupported DB_STENCIL_CONTROL face %u operation %u", (unsigned)back, op);
    }
    return (rl_orbis_stencil_face){ .compare = (ctrl >> (back ? 20 : 8)) & 7,
        .fail = ops & 15, .pass = (ops >> 4) & 15, .zfail = (ops >> 8) & 15,
        .reference = mask & 255, .mask = (mask >> 8) & 255, .write_mask = (mask >> 16) & 255 };
}

static bool stencil_writes(rl_orbis_stencil_face f)
{
    return f.write_mask && (f.fail || f.pass || f.zfail);
}

/** @brief Mesa d31140da gfx103.json, ac_descriptors.c and GFX10 AddrLib:
 * Navi1x 16 pipes, one sample, 32 KiB pipe-aligned metadata blocks. */
static void depth_metadata(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_depth *z)
{
    uint32_t surface = rl_orbis_pm4_reg(p, 0xA2AF), stencil = rl_orbis_pm4_reg(p, 0xA011);
    uint32_t info = rl_orbis_pm4_reg(p, 0xA010), planes = (info >> 23) & 15;
    if (surface != 0x40002)
        rl_orbis_pm4_fail(p, k, "unsupported DB_HTILE_SURFACE requires PIPE_ALIGNED FULL_CACHE without VRS");
    if (rl_orbis_pm4_reg(p, 0xA003) || rl_orbis_pm4_reg(p, 0xA004))
        rl_orbis_pm4_fail(p, k, "unsupported HTILE DB_RENDER_OVERRIDE");
    z->htile_tc = (info & (1u << 11)) != 0;
    if (planes != (z->htile_tc ? 5u : (info & (1u << 27)) ? 15u : 0u))
        rl_orbis_pm4_fail(p, k, "unsupported HTILE DECOMPRESS_ON_N_ZPLANES");
    z->htile_zs = !(stencil & (1u << 29));
    if (!p->written[RL_PM4_CONTEXT][0x11] ||
        (z->htile_zs ? ((stencil & ~0x08000800u) != 0x181 || !z->zrange_precision ||
                        ((stencil ^ info) & 0x800)) :
                       (z->stencil_test || (stencil != 0x20000000 && stencil != 0x20000180))))
        rl_orbis_pm4_fail(p, k, "unsupported HTILE DB_STENCIL_INFO or ZRANGE_PRECISION");
    if (z->image.pipe_bank_xor || (z->stencil_test && z->stencil.pipe_bank_xor))
        rl_orbis_pm4_fail(p, k, "unsupported HTILE pipe/bank XOR");
    if ((z->image.width | z->image.height) & 7)
        rl_orbis_pm4_fail(p, k, "unsupported HTILE partial edge block");
    uint32_t lo = rl_orbis_pm4_reg(p, 0xA005), hi = rl_orbis_pm4_reg(p, 0xA01E);
    uint64_t base = ((uint64_t)hi << 40) | ((uint64_t)lo << 8);
    uint32_t bytes = ((z->image.width + 1023) / 1024) * ((z->image.height + 511) / 512) * 32768;
    if (hi > 255 || !base || (base & 32767) || base > (UINT64_C(1) << 48) - bytes)
        rl_orbis_pm4_fail(p, k, "invalid DB_HTILE_DATA_BASE or metadata span");
    z->htile = (rl_orbis_attachment){ .address = base, .pitch = bytes, .storage_rows = 1 };
}

static void attachments(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_pm4_draw *d)
{
    uint32_t cb = rl_orbis_pm4_reg(p, 0xA202), mask = rl_orbis_pm4_reg(p, 0xA08E);
    const uint8_t *written = p->written[RL_PM4_CONTEXT];
    uint32_t context_base = p->profile->ranges[RL_PM4_CONTEXT].first;
    bool have_mask = written[0xA08E - context_base];
    if (!written[0xA202 - context_base] && (mask || (!have_mask && rl_orbis_pm4_reg(p, 0xA1C5))))
        rl_orbis_pm4_fail(p, k, "unwritten CB_COLOR_CONTROL");
    if (cb == 0xCC0010 && !have_mask)
        rl_orbis_pm4_fail(p, k, "unwritten CB_TARGET_MASK");
    if (cb & 2)
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR_CONTROL[1]");
    bool depth_only = cb == 0xCC0000 && rl_orbis_pm4_reg(p, 0xA1C4) == 1 && !rl_orbis_pm4_reg(p, 0xA1C5);
    if (cb && cb != 0xCC0010 && !depth_only)
        rl_orbis_pm4_fail(p, k, "unsupported CB_COLOR_CONTROL.MODE or ROP3 %#x", cb);
    unsigned n = rl_orbis_color_count(rl_orbis_pm4_reg(p, 0xA1C5));
    for (unsigned i = 0; cb && !depth_only && i < 8; i++) {
        d->color[i].write_mask = (mask >> (4 * i)) & 15;
        bool exported = n > 1 && i < n;
        if (exported && (!p->written[RL_PM4_CONTEXT][0xA318 + 15 * i - p->profile->ranges[RL_PM4_CONTEXT].first] ||
                         !rl_orbis_pm4_reg(p, 0xA31C + 15 * i)))
            rl_orbis_pm4_fail(p, k, "export without CB_COLOR%u target", i);
        if (exported || d->color[i].write_mask)
            color(p, k, i, &d->color[i]);
    }
    uint32_t ctrl = rl_orbis_pm4_reg(p, 0xA200);
    if (rl_orbis_pm4_reg(p, 0xA000) & (1u << 13))
        rl_orbis_pm4_fail(p, k, "unsupported DB_RENDER_CONTROL[13]");
    if (rl_orbis_pm4_reg(p, 0xA000))
        rl_orbis_pm4_fail(p, k, "unsupported DB_RENDER_CONTROL");
    if ((ctrl & 1) && !(ctrl & 2))
        rl_orbis_pm4_fail(p, k, "unsupported STENCIL_ENABLE without Z_ENABLE");
    if ((ctrl & ~0x700770u) && (ctrl & ~((ctrl & 1) ? 0x7007FFu : 0x7Eu)))
        rl_orbis_pm4_fail(p, k, "unsupported DB_DEPTH_CONTROL %#x", ctrl);
    /** @brief Mesa d31140da gfx103.json and radv_cmd_buffer.c:13610-13691:
     * DB_DEPTH_BOUNDS_MIN/MAX hold the Vulkan limits as float bits. */
    if (ctrl & 8) {
        if (!(ctrl & 2))
            rl_orbis_pm4_fail(p, k, "unsupported DEPTH_BOUNDS_ENABLE without Z_ENABLE");
        d->depth.bounds = true;
        uint32_t lo = rl_orbis_pm4_reg(p, 0xA008), hi = rl_orbis_pm4_reg(p, 0xA009);
        float min, max;
        memcpy(&min, &lo, sizeof min);
        memcpy(&max, &hi, sizeof max);
        if (!isfinite(min) || min < 0 || min > 1)
            rl_orbis_pm4_fail(p, k, "unsupported DB_DEPTH_BOUNDS_MIN outside [0,1]");
        if (!isfinite(max) || max < 0 || max > 1)
            rl_orbis_pm4_fail(p, k, "unsupported DB_DEPTH_BOUNDS_MAX outside [0,1]");
        d->depth.bounds_min = min;
        d->depth.bounds_max = max;
    }
    if (!(ctrl & 2))
        return;
    uint32_t info = rl_orbis_pm4_reg(p, 0xA010), size = rl_orbis_pm4_reg(p, 0xA007);
    bool htile = (info & (1u << 29)) != 0;
    if (htile && (info & ~0xAF800800u) != 0x183) {
        uint32_t view = rl_orbis_pm4_reg(p, 0xA002), last = ((view >> 13) & 2047) | ((view >> 30) << 11);
        rl_orbis_pm4_fail(p, k, "unsupported DB_Z_INFO.TILE_SURFACE_ENABLE (HTILE) layout=%u format=%u samples=%u layers=%u..%u mip=%u max_mip=%u",
                          (info >> 4) & 31, info & 3, 1u << ((info >> 2) & 3), view & 8191, last, (view >> 26) & 15, (info >> 16) & 15);
    }
    if (info & 12)
        rl_orbis_pm4_fail(p, k, "unsupported DB_Z_INFO.NUM_SAMPLES");
    uint32_t mode = (info >> 4) & 31;
    if (mode && mode != RL_ORBIS_64KB_Z_X)
        rl_orbis_pm4_fail(p, k, "unsupported DB_Z_INFO.SW_MODE");
    d->depth.zrange_precision = (info >> 31) != 0;
    if (htile)
        info &= ~0x2F800800u;
    info &= ~0x800001F0u;
    if (info != 1 && info != 3)
        rl_orbis_pm4_fail(p, k, "unsupported DB_Z_INFO format or control %#x", info);
    /** @brief Mesa gfx103.json DB_DEPTH_VIEW and ac_descriptors.c:1080-1088.
     * Single-mip linear Z uses the same aligned row pitch in each slice.
     * Z_READ_ONLY is bit 24. Console behavior with Z writes enabled is unknown. */
    uint32_t view = rl_orbis_pm4_reg(p, 0xA002), first = view & 8191;
    uint32_t last = ((view >> 13) & 2047) | ((view >> 30) << 11);
    if ((view & (1u << 24)) && (ctrl & 4))
        rl_orbis_pm4_fail(p, k, "unsupported DB_DEPTH_VIEW.Z_READ_ONLY with Z_WRITE_ENABLE");
    bool stencil_read_only = (view & (1u << 25)) != 0;
    if (stencil_read_only && !(ctrl & 1))
        rl_orbis_pm4_fail(p, k, "unsupported DB_DEPTH_VIEW.STENCIL_READ_ONLY without stencil");
    if ((view & 0x3C000000u) || (size & 0xC000C000u) || first > last)
        rl_orbis_pm4_fail(p, k, "unsupported DB_DEPTH_VIEW or DB_DEPTH_SIZE_XY");
    if ((first || last) && (mode || (ctrl & 1)))
        rl_orbis_pm4_fail(p, k, "unsupported tiled or stencil DB_DEPTH_VIEW");
    d->depth.test = true;
    d->depth.write = (ctrl & 4) != 0;
    d->depth.compare = (ctrl >> 4) & 7;
    uint32_t lo = rl_orbis_pm4_reg(p, 0xA012), hi = rl_orbis_pm4_reg(p, 0xA01A);
    if (d->depth.write && (lo != rl_orbis_pm4_reg(p, 0xA014) || hi != rl_orbis_pm4_reg(p, 0xA01C)))
        rl_orbis_pm4_fail(p, k, "separate DB_Z_WRITE_BASE unsupported");
    if (!surface(p, k, &d->depth.image, lo, hi, 1 + (size & 0x3FFF), 1 + (size >> 16), info == 1 ? 2 : 4, mode))
        return;
    uint64_t stride = (uint64_t)d->depth.image.pitch * d->depth.image.storage_rows;
    if (stride * (last + 1) > (UINT64_C(1) << 48) - d->depth.image.address)
        rl_orbis_pm4_fail(p, k, "DB_DEPTH_VIEW slice address overflow");
    d->depth.image.address += stride * first;
    d->depth.extra_layers = last - first;
    if (ctrl & 1) {
        if (info != 3 || mode != RL_ORBIS_64KB_Z_X || (!htile && rl_orbis_pm4_reg(p, 0xA011) != 0x181))
            rl_orbis_pm4_fail(p, k, "STENCIL_ENABLE requires D32 Z_X and DB_STENCIL_INFO S8 Z_X");
        d->depth.stencil_test = true;
        d->depth.front = stencil_face(p, k, ctrl, false);
        d->depth.back = (ctrl & 128) ? stencil_face(p, k, ctrl, true) : d->depth.front;
        d->depth.stencil_write = stencil_writes(d->depth.front) || stencil_writes(d->depth.back);
        if (stencil_read_only && d->depth.stencil_write)
            rl_orbis_pm4_fail(p, k, "unsupported DB_DEPTH_VIEW.STENCIL_READ_ONLY with stencil writes");
        lo = rl_orbis_pm4_reg(p, 0xA013);
        hi = rl_orbis_pm4_reg(p, 0xA01B);
        if (d->depth.stencil_write && (lo != rl_orbis_pm4_reg(p, 0xA015) || hi != rl_orbis_pm4_reg(p, 0xA01D)))
            rl_orbis_pm4_fail(p, k, "separate DB_STENCIL_WRITE_BASE unsupported");
        surface(p, k, &d->depth.stencil, lo, hi, d->depth.image.width, d->depth.image.height, 1, mode);
    }
    if (htile)
        depth_metadata(p, k, &d->depth);
}

/** @brief Mesa gfx10.json VGT_DI_PRIM_TYPE and VGT_INDEX_TYPE_MODE.
 * Check the entire DMA span before the consumer can touch guest memory. */
static bool input_assembly(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_pm4_draw *d)
{
    uint32_t primitive = rl_orbis_pm4_reg(p, 0xC242);
    uint32_t output = rl_orbis_pm4_reg(p, 0xA29B);
    if (primitive > RL_ORBIS_PRIM_TRIANGLE_STRIP && !(primitive == RL_ORBIS_PRIM_RECTANGLES && output == 3))
        rl_orbis_pm4_fail(p, k, "unsupported VGT_PRIMITIVE_TYPE %u/%u", primitive, output);
    if (primitive == RL_ORBIS_PRIM_RECTANGLES && (d->opcode != RL_PM4_DRAW_INDEX_AUTO || !d->count || d->count % 3))
        rl_orbis_pm4_fail(p, k, "rectangle requires AUTO triples: opcode %#x count %u", d->opcode, d->count);
    raster(p, k, &d->raster, 0);
    attachments(p, k, d);
    d->primitive = (rl_orbis_primitive)primitive;
    if (k->opcode != 0x24 && k->opcode != 0x25)
        d->instances = rl_orbis_pm4_reg(p, 0xC24D);
    /** @brief Mesa d31140da radv_cmd_buffer.c writes the GFX9+ UCONFIG
     * restart control and the GFX10.3 per-draw VRS rate. GE_PC_ALLOC only
     * sizes parameter cache oversubscription (radv_shader_graphics.c). */
    uint32_t ge = rl_orbis_pm4_reg(p, 0xC24B);
    if (ge && d->opcode == RL_PM4_DRAW_INDEX_AUTO)
        rl_orbis_pm4_fail(p, k, "unsupported GE_MULTI_PRIM_IB_RESET_EN on AUTO");
    if (rl_orbis_pm4_reg(p, 0xC263))
        rl_orbis_pm4_fail(p, k, "unsupported GE_VRS_RATE");
    if (rl_orbis_pm4_reg(p, 0xC260) & ~0x7FFu)
        rl_orbis_pm4_fail(p, k, "unsupported GE_PC_ALLOC reserved bits");
    if (d->opcode == RL_PM4_DRAW_INDEX_AUTO) {
        if (p->error[0])
            return false;
        p->index_type_invalid = true;
        return true;
    }
    if (p->index_type_invalid) {
        if (d->opcode != RL_PM4_DRAW_INDEX_2 || !p->written[RL_PM4_UCONFIG][0x243] ||
            !rl_orbis_local_control("RELIFT_ORBIS_KEEP_INDEX_TYPE")) {
            rl_orbis_pm4_fail(p, k, "VGT_INDEX_TYPE not restored after DRAW_INDEX_AUTO");
        } else {
            static atomic_flag logged = ATOMIC_FLAG_INIT;
            if (!atomic_flag_test_and_set_explicit(&logged, memory_order_relaxed))
                rl_log(RL_LOG_WARN, "orbis-gfx10", "RELIFT_ORBIS_KEEP_INDEX_TYPE: assuming DRAW_INDEX_2 retains explicit VGT_INDEX_TYPE after AUTO");
        }
    }
    uint32_t type = draw_index_type(p, d->instances);
    if (d->opcode == RL_PM4_DRAW_INDEX_2 && type == 0x400u)
        type = 0;
    if (type & (1u << 14))
        rl_orbis_pm4_fail(p, k, "unsupported VGT_INDEX_TYPE[14]");
    if (type > 2)
        rl_orbis_pm4_fail(p, k, "unsupported VGT_INDEX_TYPE");
    d->index_stride = type == 0 ? 2 : type == 1 ? 4 : 1;
    bool offset = d->opcode == RL_PM4_DRAW_INDEX_OFFSET_2;
    const char *name = offset ? "DRAW_INDEX_OFFSET_2" : "DRAW_INDEX_2";
    if (offset) {
        uint64_t first = k->body[1], end = first + d->count;
        if (!p->have_index_base)
            rl_orbis_pm4_fail(p, k, "DRAW_INDEX_OFFSET_2 missing INDEX_BASE");
        if (!p->have_index_size || end > p->index_size)
            rl_orbis_pm4_fail(p, k, "DRAW_INDEX_OFFSET_2 outside INDEX_BUFFER_SIZE");
        if (end > d->index_max)
            rl_orbis_pm4_fail(p, k, "DRAW_INDEX_OFFSET_2 exceeds MAX_SIZE");
        d->index_addr += first * d->index_stride;
    }
    if (d->index_addr % d->index_stride)
        rl_orbis_pm4_fail(p, k, "%s INDEX_BASE alignment %u", name, d->index_stride);
    if (d->index_addr >= (UINT64_C(1) << 48) || (uint64_t)d->count * d->index_stride > (UINT64_C(1) << 48) - d->index_addr)
        rl_orbis_pm4_fail(p, k, "%s index address overflow", name);
    uint32_t restart = rl_orbis_pm4_reg(p, 0xA2A5);
    if (restart)
        rl_orbis_pm4_fail(p, k, ge ? "both restart controls set" : "unsupported VGT_MULTI_PRIM_IB_RESET_EN");
    if (ge) {
        /** @brief Mesa d31140da radv_cmd_buffer.c:7815-7836,8657-8669.
         * Only the exact Vulkan all-ones marker at the guest index width. */
        uint32_t marker = type == 2 ? UINT8_MAX : type == 0 ? UINT16_MAX : UINT32_MAX;
        if (ge & 2)
            rl_orbis_pm4_fail(p, k, "unsupported GE_MULTI_PRIM_IB_RESET_EN.MATCH_ALL_BITS");
        if (ge & ~3u)
            rl_orbis_pm4_fail(p, k, "unsupported GE_MULTI_PRIM_IB_RESET_EN reserved bits");
        if (primitive != RL_ORBIS_PRIM_TRIANGLE_STRIP)
            rl_orbis_pm4_fail(p, k, "restart requires triangle strip");
        if (rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13))
            rl_orbis_pm4_fail(p, k, "unsupported NGG restart");
        if (rl_orbis_pm4_reg(p, 0xA102) || rl_orbis_pm4_reg(p, 0xC24A))
            rl_orbis_pm4_fail(p, k, "unsupported restart base vertex");
        if (!p->written[RL_PM4_UCONFIG][0xC243 - p->profile->ranges[RL_PM4_UCONFIG].first])
            rl_orbis_pm4_fail(p, k, "unwritten restart VGT_INDEX_TYPE");
        if (!p->written[RL_PM4_CONTEXT][0xA103 - p->profile->ranges[RL_PM4_CONTEXT].first])
            rl_orbis_pm4_fail(p, k, "unwritten VGT_MULTI_PRIM_IB_RESET_INDX");
        else if (rl_orbis_pm4_reg(p, 0xA103) != marker)
            rl_orbis_pm4_fail(p, k, "custom VGT_MULTI_PRIM_IB_RESET_INDX");
        d->restart = !p->error[0];
    }
    return !p->error[0];
}

const rl_orbis_pm4_profile rl_orbis_pm4_gfx10 = {
    .name = "gfx10.3",
    .prepare_draw = input_assembly,
    .ranges = {
        [RL_PM4_SH] = { 0x2C00, 0x400 },
        [RL_PM4_CONTEXT] = { 0xA000, 0x2000 },
        [RL_PM4_UCONFIG] = { 0xC000, 0x4000 },
    },
    .handlers = {
        [RL_PM4_NOP] = rl_orbis_pm4_nop,
        [RL_PM4_SET_BASE] = rl_orbis_pm4_set_base,
        [0x12] = unsupported_context_state,
        [0x13] = index_state,
        [RL_PM4_DISPATCH_DIRECT] = rl_orbis_pm4_dispatch_direct,
        [RL_PM4_DISPATCH_INDIRECT] = rl_orbis_pm4_dispatch_indirect,
        [0x24] = indirect_draw,
        [0x25] = indirect_draw,
        [0x2C] = indirect_multi,
        [0x38] = indirect_multi,
        [0x26] = index_state,
        [RL_PM4_DRAW_INDEX_2] = direct_draw,
        [0x28] = unsupported_context_state,
        [RL_PM4_DRAW_INDEX_AUTO] = direct_draw,
        [0x2F] = num_instances,
        [RL_PM4_DRAW_INDEX_OFFSET_2] = direct_draw,
        [RL_PM4_WRITE_DATA] = write_data,
        [0x40] = copy_data,
        [0x50] = dma_data,
        [RL_PM4_INDIRECT_BUFFER] = rl_orbis_pm4_indirect_buffer,
        [0x42] = pfp_sync_me,
        [0x46] = event_write,
        [RELEASE_MEM] = release_mem,
        [ACQUIRE_MEM] = acquire_mem,
        [0x63] = load_indirect_register_pairs,
        [0x64] = load_indirect_register_pairs,
        [RL_PM4_SET_CONTEXT_REG] = rl_orbis_pm4_set_context_reg,
        [RL_PM4_SET_SH_REG] = rl_orbis_pm4_set_sh_reg,
        [RL_PM4_SET_UCONFIG_REG] = uconfig,
        [0x7A] = uconfig,
        [0x9F] = load_indirect_register_pairs,
    },
};
