/**
 * @file pm4.c
 * @brief The shared PM4 front end (pm4.h): the packet walk, the register
 * file, indirect buffers and the handlers of the packets every profile has.
 *
 * Header layout (type 3): bits 31:30 the type, 29:16 the body length less
 * one, 15:8 the opcode, 1 the shader type (compute), 0 the predicate. A
 * type 2 packet is one filler dword. INDIRECT_BUFFER's body is the
 * buffer's address (dword aligned, high 16 bits in the second dword) and a
 * control word whose bits 19:0 are its length in dwords and bit 20 the
 * chain bit: a chained buffer replaces the rest of the current one, so the
 * walk jumps to it in place (no recursion, no depth) and counts the hops.
 */
#include "pm4.h"
#include "pm4_shadow.h"
#include "fast_writer.h"
#include "ps_walk_impl.h"
#include "agc_flip.h"

#include "orbis_int.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { IB_SIZE_MASK = 0xFFFFF, IB_CHAIN = 1u << 20, TYPE_SHIFT = 30, COUNT_SHIFT = 16, COUNT_MASK = 0x3FFF };

static void append(char *dst, size_t size, const char *separator, const char *fmt, va_list args)
{
    static const char cut[] = "\n[report cut]\n";
    size_t used = strlen(dst), sep = used ? strlen(separator) : 0;
    if (used >= size - 1) {
        memcpy(dst + size - sizeof cut, cut, sizeof cut);
        return;
    }
    if (used + sep < size) {
        memcpy(dst + used, separator, sep);
        used += sep;
        int n = vsnprintf(dst + used, size - used, fmt, args);
        if (n >= 0 && (size_t)n < size - used)
            return;
    }
    memcpy(dst + size - sizeof cut, cut, sizeof cut);
}

void rl_orbis_pm4_detail(rl_orbis_pm4 *p, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    append(p->detail, sizeof p->detail, "\n", fmt, args);
    va_end(args);
}

bool rl_orbis_pm4_fail(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const char *fmt, ...)
{
    bool drawing = p->profile == &rl_orbis_pm4_gfx10 && k &&
                   (k->opcode == RL_PM4_DRAW_INDEX_AUTO || k->opcode == RL_PM4_DRAW_INDEX_2 ||
                    k->opcode == RL_PM4_DRAW_INDEX_OFFSET_2);
    if (drawing) {
        va_list args;
        va_start(args, fmt);
        append(p->error, sizeof p->error, "; ", fmt, args);
        va_end(args);
        return false;
    }
    if (p->error[0])
        return false;
    char text[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    snprintf(p->error, sizeof p->error, "%s at %#" PRIx64 " (profile %s)", text, k ? k->addr : 0, p->profile->name);
    return false;
}

rl_orbis_pm4 *rl_orbis_pm4_new(const rl_orbis_pm4_profile *profile, rl_orbis_pm4_callbacks cb)
{
    rl_orbis_pm4 *p = calloc(1, sizeof *p);
    if (!p)
        return NULL;
    p->profile = profile;
    p->cb = cb;
    p->read = rl_orbis_read;
    p->write = rl_orbis_write;
    for (unsigned s = 0; s < RL_PM4_SPACES; s++) {
        if (!profile->ranges[s].count)
            continue;
        p->regs[s] = calloc(profile->ranges[s].count, sizeof(uint32_t));
        if (profile == &rl_orbis_pm4_gfx10)
            p->written[s] = calloc(profile->ranges[s].count, 1);
        if (!p->regs[s] || (profile == &rl_orbis_pm4_gfx10 && !p->written[s])) {
            rl_orbis_pm4_free(p);
            return NULL;
        }
    }
    return p;
}

void rl_orbis_pm4_free(rl_orbis_pm4 *p)
{
    if (!p)
        return;
    rl_shadow_stop(SH_END);
    for (unsigned s = 0; s < RL_PM4_SPACES; s++) {
        free(p->regs[s]);
        free(p->written[s]);
    }
    if (p->draw_spare)
        p->free_spare(p->draw_spare);
    free(p->ib_path);
    free(p);
}

uint32_t rl_orbis_pm4_reg(const rl_orbis_pm4 *p, uint32_t reg)
{
    for (unsigned s = 0; s < RL_PM4_SPACES; s++) {
        rl_orbis_pm4_range r = p->profile->ranges[s];
        if (r.count && reg >= r.first && reg - r.first < r.count)
            return p->regs[s][reg - r.first];
    }
    return 0;
}

bool rl_orbis_pm4_set(rl_orbis_pm4 *p, rl_orbis_pm4_space s, uint32_t reg, const uint32_t *v, uint32_t n)
{
    rl_orbis_pm4_range r = p->profile->ranges[s];
    if (!r.count || reg < r.first || reg - r.first >= r.count || n > r.count - (reg - r.first))
        return false;
    memcpy(p->regs[s] + (reg - r.first), v, (size_t)n * 4);
    if (p->written[s])
        memset(p->written[s] + (reg - r.first), 1, n);
    if (p->fast_writer.epoch) {
        if (p->fast_writer.guarded && n) {
            if (!p->fast_writer.setters)
                rl_fast_writer_reject("history register write");
            else
                --p->fast_writer.setters;
        }
        if (s == RL_PM4_SH)
            rl_fast_writer_set(p, reg, n, NULL);
    }
    return true;
}

bool rl_orbis_pm4_nop(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    (void)p;
    (void)k;
    return true;
}

bool rl_orbis_pm4_set_base(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count < 3 || k->body[0] >= RL_ORBIS_PM4_BASES)
        return rl_orbis_pm4_fail(p, k, "SET_BASE with %" PRIu32 " dwords and base index %" PRIu32, k->count, k->count ? k->body[0] : 0);
    p->base[k->body[0]] = ((uint64_t)(k->body[2] & 0xFFFF) << 32) | (k->body[1] & ~3u);
    return true;
}

/** @brief AMD cikd.h and nvd.h (Linux v6.12, MIT): both ME packets
 * put DST_SEL in 11:8, WR_ONE_ADDR in 16 and WR_CONFIRM in 20. All
 * writes here complete before the next packet, including unconfirmed
 * writes. A fixed destination receives each data word in order. */
bool rl_orbis_pm4_release_label(rl_orbis_pm4 *p, uint64_t addr, const void *src, size_t bytes)
{
    return p->worker ? rl_orbis_queue_label(addr, NULL, src, bytes) : rl_shadow_write(p, SH_LABEL, addr, src, bytes);
}

bool rl_orbis_pm4_write_data(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint32_t allowed)
{
    if (k->count < 4)
        return rl_orbis_pm4_fail(p, k, "WRITE_DATA with no payload");
    uint32_t control = k->body[0];
    unsigned dst = (control >> 8) & 15;
    if (k->predicate || (control & ~allowed))
        return rl_orbis_pm4_fail(p, k, "unsupported WRITE_DATA control %#" PRIx32 " (predicate %u)", control, (unsigned)k->predicate);
    if (dst != 1 && dst != 2 && dst != 5)
        return rl_orbis_pm4_fail(p, k, "WRITE_DATA to destination %u", dst);
    uint64_t addr = ((uint64_t)k->body[2] << 32) | k->body[1];
    if (addr & 3)
        return rl_orbis_pm4_fail(p, k, "WRITE_DATA unaligned address %#" PRIx64, addr);
    bool fixed = (control & (1u << 16)) != 0;
    size_t bytes = fixed ? 4 : (k->count - 3) * 4;
    if (addr > UINT64_MAX - (bytes - 1))
        return rl_orbis_pm4_fail(p, k, "WRITE_DATA address overflow at %#" PRIx64, addr);
    rl_shadow_stop(SH_WRITE);
    for (uint32_t i = 3; i < k->count; i += bytes / 4) {
        if (!(p->worker && bytes == 4 ? rl_orbis_pm4_release_label(p, addr, k->body + i, bytes) : rl_shadow_write(p, SH_WRITE, addr, k->body + i, bytes)))
            return rl_orbis_pm4_fail(p, k, "WRITE_DATA writes %zu bytes at %#" PRIx64 ", which is not mapped", bytes, addr);
    }
    return true;
}

static const char *const g_space[RL_PM4_SPACES] = { "config", "SH", "context", "uconfig" };

static bool set_reg(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_pm4_space s)
{
    if (k->count < 2)
        return rl_orbis_pm4_fail(p, k, "SET_%s_REG with no value", g_space[s]);
    uint32_t reg = p->profile->ranges[s].first + (k->body[0] & 0xFFFF);
    if (!rl_orbis_pm4_set(p, s, reg, k->body + 1, k->count - 1)) {
        const char *name = p->profile->reg_name ? p->profile->reg_name(reg) : NULL;
        return rl_orbis_pm4_fail(p, k, "SET_%s_REG of %" PRIu32 " registers from %#" PRIx32 " (%s) leaves the %s range", g_space[s], k->count - 1,
                                 reg * 4, name ? name : "unnamed", g_space[s]);
    }
    if (p->fast_writer.epoch && s == RL_PM4_SH)
        rl_fast_writer_set(p, reg, k->count - 1, k);
    if (p->launch_writers && s == RL_PM4_SH)
        for (uint32_t j = 0; j < k->count - 1; ++j)
            if (reg + j >= 0x2e40 && reg + j < 0x2e60)
                p->launch_writers[reg + j - 0x2e40] = k->addr + 8 + 4 * j;
    return true;
}

bool rl_orbis_pm4_set_config_reg(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k) { return set_reg(p, k, RL_PM4_CONFIG); }
bool rl_orbis_pm4_set_sh_reg(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k) { return set_reg(p, k, RL_PM4_SH); }
bool rl_orbis_pm4_set_context_reg(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k) { return set_reg(p, k, RL_PM4_CONTEXT); }
bool rl_orbis_pm4_set_uconfig_reg(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k) { return set_reg(p, k, RL_PM4_UCONFIG); }

static bool walk(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords);

bool rl_orbis_pm4_indirect_buffer(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count < 3)
        return rl_orbis_pm4_fail(p, k, "INDIRECT_BUFFER with %" PRIu32 " dwords", k->count);
    uint64_t at = ((uint64_t)(k->body[1] & 0xFFFF) << 32) | (k->body[0] & ~3u);
    if (p->depth >= RL_ORBIS_PM4_IB_DEPTH)
        return rl_orbis_pm4_fail(p, k, "INDIRECT_BUFFER to %#" PRIx64 " nests deeper than %u levels", at, RL_ORBIS_PM4_IB_DEPTH);
    unsigned saved = p->ib_used;
    p->depth++;
    bool ok = walk(p, at, k->body[2] & IB_SIZE_MASK);
    p->depth--;
    p->ib_used = saved;
    return ok;
}

bool rl_orbis_pm4_emit_draw(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_pm4_draw *d)
{
    if (p->profile->prepare_draw && !p->profile->prepare_draw(p, k, d)) {
        rl_shadow_stop(SH_FAILURE);
        if (p->diagnose_draw)
            p->diagnose_draw(p, k, d);
        return false;
    }
    if (!p->cb.draw)
        return rl_orbis_pm4_fail(p, k, "draw opcode %#" PRIx32 " with no draw callback", k->opcode);
    if (!p->shadow_draw)
        rl_shadow_stop(SH_UNKNOWN);
    if (!p->cb.draw(p->cb.user, p, k, d))
        return p->error[0] ? false : rl_orbis_pm4_fail(p, k, "the draw of opcode %#" PRIx32 " failed", k->opcode);
    if (p->wait_check.enabled && !p->wait_check.warned) {
        unsigned capacity = sizeof p->wait_check.colors / sizeof *p->wait_check.colors;
        for (unsigned i = 0; i < 8; i++) {
            if (!d->color[i].write_mask)
                continue;
            p->wait_check.mask = 0;
            p->wait_check.colors[p->wait_check.next] = d->color[i].image;
            p->wait_check.next = (p->wait_check.next + 1) % capacity;
            if (p->wait_check.count < capacity)
                p->wait_check.count++;
        }
    }
    return true;
}

bool rl_orbis_pm4_draw_index_auto(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count < 2)
        return rl_orbis_pm4_fail(p, k, "DRAW_INDEX_AUTO with %" PRIu32 " dwords", k->count);
    rl_orbis_pm4_draw d = { .addr = k->addr, .opcode = k->opcode, .count = k->body[0], .initiator = k->body[1] };
    return rl_orbis_pm4_emit_draw(p, k, &d);
}

bool rl_orbis_pm4_draw_index_2(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count < 5)
        return rl_orbis_pm4_fail(p, k, "DRAW_INDEX_2 with %" PRIu32 " dwords", k->count);
    rl_orbis_pm4_draw d = {
        .addr = k->addr,
        .opcode = k->opcode,
        .index_max = k->body[0],
        .index_addr = ((uint64_t)(k->body[2] & 0xFFFF) << 32) | k->body[1],
        .count = k->body[3],
        .initiator = k->body[4],
    };
    return rl_orbis_pm4_emit_draw(p, k, &d);
}

static bool dispatch(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_dispatch *d)
{
    rl_shadow_stop(SH_COMPUTE);
    if (!p->cb.dispatch)
        return rl_orbis_pm4_fail(p, k, "dispatch opcode %#" PRIx32 " with no dispatch callback", k->opcode);
    if (!p->cb.dispatch(p->cb.user, p, k, d))
        return rl_orbis_pm4_fail(p, k, "the dispatch of opcode %#" PRIx32 " failed", k->opcode);
    return true;
}

bool rl_orbis_pm4_dispatch_direct(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count < 4)
        return rl_orbis_pm4_fail(p, k, "DISPATCH_DIRECT with %" PRIu32 " dwords", k->count);
    rl_orbis_pm4_dispatch d = { k->addr, k->opcode, k->body[0], k->body[1], k->body[2], k->body[3], k->header };
    return dispatch(p, k, &d);
}

/** @brief AMD PAL c5e80007 PM4_MEC_DISPATCH_INDIRECT carries an absolute address on GFX10.
 * Its three payload words differ from the two-word graphics-engine form.
 */
bool rl_orbis_pm4_dispatch_indirect(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count < 2)
        return rl_orbis_pm4_fail(p, k, "DISPATCH_INDIRECT with %" PRIu32 " dwords", k->count);
    bool mec = p->profile == &rl_orbis_pm4_gfx10 && k->count == 3;
    uint64_t at;
    uint32_t initiator;
    if (mec) {
        at = ((uint64_t)k->body[1] << 32) | k->body[0];
        initiator = k->body[2];
        if (k->header != 0xc0021600u || initiator != 0x41 || (at & 3))
            return rl_orbis_pm4_fail(p, k, "unsupported MEC DISPATCH_INDIRECT control, initiator or alignment");
    } else {
        at = p->base[1] + k->body[0];
        initiator = k->body[1];
    }
    if (p->profile == &rl_orbis_pm4_gfx10 && ((at & 3) || at > (UINT64_C(1) << 48) - 12 || (!mec && k->count != 2)))
        return rl_orbis_pm4_fail(p, k, "DISPATCH_INDIRECT invalid argument span");
    uint32_t xyz[3];
    if ((mec ? !at : !p->base[1]) || !rl_shadow_read(p, SH_INDIRECT, at, xyz, sizeof xyz))
        return rl_orbis_pm4_fail(p, k, "DISPATCH_INDIRECT reads its group counts at %#" PRIx64 ", which is not mapped", at);
    rl_orbis_pm4_dispatch d = { k->addr, k->opcode, xyz[0], xyz[1], xyz[2], initiator, k->header };
    return dispatch(p, k, &d);
}

/** @brief Single-owner authored queue, not an SDK handle or a native ring ABI.
 * Every dispatch fences and writes back before the next packet fetch. */
rl_orbis_pm4 *rl_orbis_pm4_map_mec(rl_orbis_pm4_callbacks cb, uint64_t addr, uint64_t bytes)
{
    if (!cb.dispatch || cb.draw || cb.flip || !addr || !bytes || ((addr | bytes) & 3) || bytes > UINT64_MAX - addr)
        return NULL;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    if (p) {
        p->ordered_memory = true;
        p->mec_begin = addr;
        p->mec_end = addr + bytes;
    }
    return p;
}

/** @brief Restrict the authored stream to compute registers and synchronous packets.
 * No nested streams, graphics labels or host-side cache approximations. */
static bool mec_packet(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    const uint32_t *b = k->body;
    if (k->header == 0xc0027900u && k->body[0] == 0x342 && (k->body[1] >> 16 == 0xc801 || k->body[1] >> 16 == 0xc802))
        return true;
    switch (k->opcode) {
    case 0x22:
    case 0x40:
    case 0x50:
        return true;
    case RL_PM4_SET_SH_REG:
        if ((k->header & 255) == 2 && k->count >= 2 && b[0] >= 0x200 && b[0] < 0x260 && k->count - 1 <= 0x260 - b[0])
            return true;
        break;
    case RL_PM4_DISPATCH_DIRECT:
        return k->header == 0xc0031500u || rl_orbis_pm4_fail(p, k, "unsupported MEC DISPATCH_DIRECT");
    case RL_PM4_DISPATCH_INDIRECT:
        return k->header == 0xc0021600u || rl_orbis_pm4_fail(p, k, "unsupported MEC DISPATCH_INDIRECT");
    case 0x46:
        return (k->header == 0xc0004600u && b[0] == 0x407) || rl_orbis_pm4_fail(p, k, "unsupported MEC EVENT_WRITE");
    case 0x49:
        if (k->header == 0xc0064900u && b[0] == 0x514 && (b[1] == 0x20000000 || (b[1] == 0x22000000 && p->cb.interrupt)) && !b[5] && !b[6])
            return true;
        return rl_orbis_pm4_fail(p, k, "unsupported MEC RELEASE_MEM");
    /** @brief Zero-range ACB captures: obSCEne de5efc40 agc.c:22425-22432,
     * report-20261013-172400.log:23581-23597. The dispatch callback has
     * already waited for its fence and published stores before this point. */
    case 0x58:
        if (k->header == 0xc0065800u && !(b[0] | b[1] | b[2] | b[3] | b[4] | b[5]) && !(b[6] & ~0x1000u))
            return true;
        return rl_orbis_pm4_fail(p, k, "unsupported MEC ACQUIRE_MEM");
    }
    return rl_orbis_pm4_fail(p, k, "unsupported MEC packet %#x", k->header);
}

static bool acb_packet(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, bool single, bool stream)
{
    if (k->header == 0xc0033700u && (single || stream)) {
        if (k->body[0] == 0x00100200u && !(k->body[1] & 3) && (k->body[1] || k->body[2]) && k->body[2] <= UINT16_MAX)
            return true;
        return rl_orbis_pm4_fail(p, k, "unsupported ACB label control or destination");
    }
    if (single && k->header == 0xc0064900u && rl_orbis_local_control("AgcReleaseClock"))
        return true;
    if (!stream)
        return rl_orbis_pm4_fail(p, k, "unsupported ACB release or write packet");
    return mec_packet(p, k);
}

static bool agc_tagged_wait(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint64_t end, size_t *bytes)
{
    rl_shadow_stop(SH_WAIT);
    const bool compute = !(k->header & 4);
    const char *name = compute ? "sceAgcAcbWaitRegMem" : "sceAgcDcbWaitRegMem";
    if (!p->ordered_memory || !rl_orbis_local_control(name))
        return rl_orbis_pm4_fail(p, k, "WAIT_REG_MEM tagged wait requires ordered memory and %s opt-in", name);
    bool wide = k->body[1] >> 16 == 0xc802;
    unsigned tail = wide ? 9 : 7;
    *bytes = (tail + 7) * 4;
    uint32_t w[12];
    uint64_t addr = (uint64_t)(k->body[1] & 0xffff) << 32 | k->body[2];
    if (end - k->addr < *bytes || !rl_shadow_read(p, SH_COMMAND, k->addr + 16, w, *bytes - 16) ||
        w[0] != (wide ? 0xc0079300u : 0xc0053c00u) || (w[1] & ~0x06000007u) != 0x10 || (w[1] & 7) == 7 ||
        w[2] != (uint32_t)addr || w[3] != addr >> 32 || !addr || (addr & (wide ? 7 : 3)) ||
        w[tail - 1] > UINT16_MAX || w[tail] != (0xc0017900u | (k->header & 4)) || w[tail + 1] != 0x342 || w[tail + 2] != 0xc8000000)
        return rl_orbis_pm4_fail(p, k, "WAIT_REG_MEM invalid tagged comparison");
    uint64_t ref = wide ? (uint64_t)w[5] << 32 | w[4] : w[4];
    uint64_t mask = wide ? (uint64_t)w[7] << 32 | w[6] : w[5];
    const size_t width = wide ? 8 : 4;
    const uint64_t start = rl_clock_ns();
    do {
        uint8_t label[8];
        if (!(p->worker ? rl_orbis_queue_label(addr, label, NULL, width) : rl_shadow_read(p, SH_LABEL, addr, label, width)))
            return rl_orbis_pm4_fail(p, k, "WAIT_REG_MEM unreadable label");
        uint64_t value = (wide ? rl_ld64(label, 0) : rl_ld32(label, 0)) & mask;
        bool passed[] = { true, value < ref, value <= ref, value == ref, value != ref, value >= ref, value > ref };
        if (passed[w[1] & 7]) {
            if (p->wait_check.enabled && (w[1] & 7) == 3 && p->wait_check.mask && mask == p->wait_check.mask &&
                addr == p->wait_check.label && ref == (p->wait_check.value & mask)) {
                p->wait_check.count = p->wait_check.next = 0;
                p->wait_check.mask = 0;
            }
            return true;
        }
        if (rl_clock_ns() - start >= UINT64_C(1000000000))
            return rl_orbis_pm4_fail(p, k, "WAIT_REG_MEM unsatisfied tagged comparison: timeout after 1 s");
        rl_sleep_ns(100000);
    } while (!p->worker || !rl_orbis_queue_cancelled());
    return false;
}

static bool condition_read(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint64_t addr, size_t n, bool *positive)
{
    rl_shadow_stop(SH_WAIT);
    uint8_t data[8];
    if (!addr || addr >> 48 || (addr & (n - 1)) ||
        !(p->worker ? rl_orbis_queue_label(addr, data, NULL, n) : rl_shadow_read(p, SH_LABEL, addr, data, n)))
        return rl_orbis_pm4_fail(p, k, "invalid or unreadable condition address");
    *positive = (n == 8 ? rl_ld64(data, 0) : rl_ld32(data, 0)) != 0;
    return true;
}

static bool set_predication(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    const uint32_t *w = k->body;
    if (!p->ordered_memory || !rl_orbis_local_control("sceAgcDcbSetPredication") || k->header != 0xc0022000 ||
        (w[0] & ~0x70100u) || w[2] > 0xff)
        return rl_orbis_pm4_fail(p, k, "SET_PREDICATION unsupported control, address or missing opt-in");
    uint32_t op = w[0] >> 16;
    uint64_t addr = (uint64_t)w[2] << 32 | w[1];
    if (!op && !addr) {
        p->predicate_set = p->predicate_pass = false;
        return true;
    }
    if (op != 3 && op != 4)
        return rl_orbis_pm4_fail(p, k, "SET_PREDICATION unsupported operation %u", op);
    bool positive;
    if (!condition_read(p, k, addr, op == 3 ? 8 : 4, &positive))
        return false;
    p->predicate_set = true;
    p->predicate_pass = positive == ((w[0] & 0x100) != 0);
    return true;
}

static bool predicable(uint32_t opcode)
{
    switch (opcode) {
    case RL_PM4_DRAW_INDEX_2: case RL_PM4_DRAW_INDEX_AUTO: case RL_PM4_DRAW_INDEX_OFFSET_2:
    case RL_PM4_DISPATCH_DIRECT: case RL_PM4_DISPATCH_INDIRECT: case RL_PM4_WRITE_DATA:
    case 0x24: case 0x25: case 0x2c: case 0x38: case 0x40: case 0x50:
        return true;
    default:
        return false;
    }
}

static bool ib_enter(rl_orbis_pm4 *p, uint64_t addr)
{
    if (p->ib_used == p->ib_capacity) {
        unsigned size = p->ib_capacity ? p->ib_capacity * 2 : 16;
        uint64_t *path = realloc(p->ib_path, sizeof *path * size);
        if (!path)
            return false;
        p->ib_path = path;
        p->ib_capacity = size;
    }
    p->ib_path[p->ib_used++] = addr;
    return true;
}

static bool walk(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords)
{
    if (p->worker && p->profile == &rl_orbis_pm4_gfx10 && !ib_enter(p, addr))
        return rl_orbis_pm4_fail(p, NULL, "INDIRECT_BUFFER cannot allocate active path");
    bool stream = p->acb && p->ordered_memory && p->profile == &rl_orbis_pm4_gfx10 && rl_orbis_local_control("sceAgcDriverSubmitAcb");
    if (p->fast_writer.epoch)
        rl_fast_writer_watch(p->fast_writer.epoch, addr, dwords);
    uint64_t start_addr = addr, end = addr + dwords * 4;
    while (addr < end) {
        if (p->worker && rl_orbis_queue_cancelled())
            return false;
        rl_orbis_pm4_packet k = { .addr = addr };
        if (!rl_shadow_read(p, SH_COMMAND, addr, &k.header, 4))
            return rl_orbis_pm4_fail(p, &k, "the command buffer is not mapped");
        unsigned type = k.header >> TYPE_SHIFT;
        if (p->fast_writer.guarded && (type != 3 || (k.header & 3))) {
            rl_fast_writer_reject("history unknown packet");
            return false;
        }
        if (type == 2) {
            if (p->acb)
                return rl_orbis_pm4_fail(p, &k, "unsupported ACB type 2 packet");
            addr += 4;
            continue;
        }
        if (type != 3)
            return rl_orbis_pm4_fail(p, &k, "type %u packet %#" PRIx32 " (only types 2 and 3 are read)", type, k.header);
        k.opcode = (k.header >> 8) & 0xFF;
        k.count = ((k.header >> COUNT_SHIFT) & COUNT_MASK) + 1;
        if (p->profile == &rl_orbis_pm4_gfx10 && k.header == 0xffff1000u)
            k.count = 0;
        k.predicate = (k.header & 1) != 0;
        k.compute = (k.header & 2) != 0;
        if (addr + 4 + (uint64_t)k.count * 4 > end) {
            if (p->observe) {
                rl_shadow_stop(SH_HOOK);
                p->observe(p, &k);
            }
            return rl_orbis_pm4_fail(p, &k, "opcode %#" PRIx32 " with %" PRIu32 " dwords runs past the buffer's end", k.opcode, k.count);
        }
        if (k.predicate && p->predicate_set) {
            if (!predicable(k.opcode))
                return rl_orbis_pm4_fail(p, &k, "unsupported predicated opcode %#x", k.opcode);
            if (!p->predicate_pass) {
                ++p->packets;
                addr += 4 + (uint64_t)k.count * 4;
                continue;
            }
            k.header &= ~1u;
            k.predicate = false;
        }
        if (k.count && !rl_shadow_read(p, SH_COMMAND, addr + 4, p->body, (size_t)k.count * 4)) {
            if (p->observe) {
                rl_shadow_stop(SH_HOOK);
                p->observe(p, &k);
            }
            return rl_orbis_pm4_fail(p, &k, "the body of opcode %#" PRIx32 " is not mapped", k.opcode);
        }
        k.body = p->body;
        if (p->fast_writer.epoch && !rl_fast_writer_packet(p, &k))
            return false;
        if (p->observe) {
            rl_shadow_stop(SH_HOOK);
            p->observe(p, &k);
        }
        if (p->acb && !acb_packet(p, &k, addr == start_addr && k.count + 1 == dwords, stream))
            return false;
        const char *rewind = k.compute ? "sceAgcAcbRewind" : "sceAgcDcbRewind";
        if (!p->mec_end && p->profile == &rl_orbis_pm4_gfx10 && k.opcode == 0x59 && rl_orbis_local_control(rewind)) {
            rl_shadow_stop(SH_REWIND);
            if ((k.header & ~2u) != 0xc0005900u)
                return rl_orbis_pm4_fail(p, &k, "REWIND unsupported header");
            const uint64_t start = p->worker ? rl_clock_ns() : 0;
            uint32_t control = k.body[0];
            while (!control && p->worker && !rl_orbis_queue_cancelled() && rl_clock_ns() - start < UINT64_C(1000000000)) {
                if (!rl_orbis_queue_label(addr + 4, &control, NULL, sizeof control))
                    return rl_orbis_pm4_fail(p, &k, "REWIND unreadable control");
                if (!control)
                    rl_sleep_ns(100000);
            }
            if (control != 0x80000000u)
                return rl_orbis_pm4_fail(p, &k, "REWIND invalid or unsatisfied control");
            ++p->packets;
            addr += 8;
            continue;
        }
        if (p->mec_end && !mec_packet(p, &k))
            return false;
        if (p->profile == &rl_orbis_pm4_gfx10 && k.opcode == 0x22) {
            const char *name = p->acb || p->mec_end ? "sceAgcAcbCondExec" : "sceAgcDcbCondExec";
            if (!p->ordered_memory || !rl_orbis_local_control(name) || k.header != 0xc0032200 || k.body[2] ||
                k.body[3] > 0x3fff || k.body[3] > (end - addr - 20) / 4)
                return rl_orbis_pm4_fail(p, &k, "COND_EXEC invalid control, span or missing %s opt-in", name);
            uint64_t label = (uint64_t)k.body[1] << 32 | k.body[0];
            bool positive;
            if (!condition_read(p, &k, label, 4, &positive))
                return false;
            addr += 20 + (positive ? 0 : 4 * k.body[3]);
            ++p->packets;
            continue;
        }
        if (p->profile == &rl_orbis_pm4_gfx10 && k.opcode == 0x20) {
            if (!set_predication(p, &k))
                return false;
            addr += 16;
            ++p->packets;
            continue;
        }
        if (p->profile == &rl_orbis_pm4_gfx10 && k.header == 0xc0017904 && k.body[0] == 0x342 && k.body[1] == 0xc6000005) {
            uint32_t words[13];
            if (end - addr < 64 || !rl_shadow_read(p, SH_COMMAND, addr + 12, words, sizeof words) ||
                (words[0] != 0xc0083800 && words[0] != 0xc0082c00) || words[10] != 0xc0017904 ||
                words[11] != 0x342 || words[12] != 0xc6000000)
                return rl_orbis_pm4_fail(p, &k, "invalid indirect multi tag or span");
            rl_orbis_pm4_packet draw = { .addr = addr + 12, .header = words[0], .opcode = (words[0] >> 8) & 255,
                .count = 9, .body = words + 1 };
            if (!p->profile->handlers[draw.opcode](p, &draw))
                return false;
            p->packets += 3;
            addr += 64;
            continue;
        }
        if (p->profile == &rl_orbis_pm4_gfx10 && k.header == 0xc0017904 && k.body[0] == 0x342 &&
            (k.body[1] >> 24) == 0xcb) {
            if (!rl_orbis_agc_first_wait(p, &k, end))
                return false;
            addr += RL_ORBIS_AGC_WAIT_DWORDS * 4u;
            p->packets += 4;
            continue;
        }
        if (p->profile == &rl_orbis_pm4_gfx10 && (k.header & ~4u) == 0xc0027900u && k.body[0] == 0x342 &&
            (k.body[1] >> 16 == 0xc801 || k.body[1] >> 16 == 0xc802)) {
            size_t bytes;
            if (!agc_tagged_wait(p, &k, end, &bytes))
                return false;
            addr += bytes;
            p->packets += 3;
            continue;
        }
        if (rl_orbis_agc_flip_starts(p, &k)) {
            if (!rl_orbis_agc_flip_decode(p, &k, end))
                return false;
            addr += RL_ORBIS_AGC_FLIP_DWORDS * 4u;
            p->packets += 4;
            continue;
        }
        if (rl_orbis_agc_flip_waits_on_label(p, &k))
            return rl_orbis_pm4_fail(p, &k, "AGC flip release-label wait is not implemented");
        rl_orbis_pm4_handler *h = p->profile->handlers[k.opcode];
        if (!h)
            return rl_orbis_pm4_fail(p, &k, "opcode %#" PRIx32 " in profile %s", k.opcode, p->profile->name);
        p->packets++;
        if (p->profile == &rl_orbis_pm4_gfx10 && k.opcode == RL_PM4_INDIRECT_BUFFER) {
            if (k.count != 3 || (k.body[0] & 3) || k.body[1] > UINT16_MAX)
                return rl_orbis_pm4_fail(p, &k, "INDIRECT_BUFFER invalid length, alignment or upper address");
            uint64_t target = (uint64_t)k.body[1] << 32 | k.body[0];
            uint32_t size = k.body[2] & IB_SIZE_MASK;
            if (!target || !size || target > (UINT64_C(1) << 48) - (uint64_t)size * 4)
                return rl_orbis_pm4_fail(p, &k, "INDIRECT_BUFFER empty or out of range at submission");
            for (unsigned i = 0; i < p->ib_used; ++i) {
                if (p->ib_path[i] == target)
                    return rl_orbis_pm4_fail(p, &k, "INDIRECT_BUFFER cycle");
            }
            if (p->worker && (k.body[2] & IB_CHAIN) && !ib_enter(p, target))
                return rl_orbis_pm4_fail(p, &k, "INDIRECT_BUFFER cannot allocate chain path");
        }
        if (k.opcode == RL_PM4_INDIRECT_BUFFER && h == rl_orbis_pm4_indirect_buffer && k.count >= 3 && (k.body[2] & IB_CHAIN)) {
            if (++p->hops > RL_ORBIS_PM4_CHAIN_HOPS)
                return rl_orbis_pm4_fail(p, &k, "INDIRECT_BUFFER chains more than %u times in one submit", RL_ORBIS_PM4_CHAIN_HOPS);
            addr = ((uint64_t)(k.body[1] & 0xFFFF) << 32) | (k.body[0] & ~3u);
            if (p->fast_writer.epoch)
                rl_fast_writer_watch(p->fast_writer.epoch, addr, k.body[2] & IB_SIZE_MASK);
            end = addr + (uint64_t)(k.body[2] & IB_SIZE_MASK) * 4;
            continue;
        }
        if (!h(p, &k))
            return false;
        addr += 4 + (uint64_t)k.count * 4;
    }
    return true;
}

static bool run_commands(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords)
{
    p->error[0] = 0;
    p->detail[0] = 0;
    p->depth = 0;
    p->hops = 0;
    p->ib_used = 0;
    p->predicate_set = p->predicate_pass = false;
    p->published_color = false;
    if (p->profile == &rl_orbis_pm4_gfx10) {
        const char *samples = getenv("RELIFT_ORBIS_CHECK_SAMPLES");
        p->trace_samples = samples && !strcmp(samples, "1");
        p->sample_hits = p->sample_misses = 0;
        const char *check = getenv("RELIFT_ORBIS_CHECK_WAITS");
        p->wait_check.enabled = check && !strcmp(check, "1");
        if (p->wait_check.enabled) {
            p->wait_check.warned = false;
            p->wait_check.count = p->wait_check.next = 0;
            p->wait_check.mask = 0;
        }
    }
    if (p->acb || p->mec_end)
        rl_shadow_stop(SH_ACB);
    if (p->mec_end && (!dwords || (addr & 3) || addr < p->mec_begin || addr >= p->mec_end || dwords > (p->mec_end - addr) / 4))
        return rl_orbis_pm4_fail(p, NULL, "submission outside the mapped MEC command span");
    if (rl_shadow_on() && (p->profile != &rl_orbis_pm4_gfx10 || p->read != rl_orbis_agc_read || p->write != rl_orbis_agc_write))
        rl_shadow_stop(SH_UNKNOWN);
    bool ok = walk(p, addr, dwords);
    if (!ok && p->fast_writer.epoch)
        rl_fast_writer_stop();
    if (rl_shadow_on()) {
        rl_shadow_stop(!ok ? SH_FAILURE : p->observe_done ? SH_HOOK : SH_END);
        rl_shadow_report();
    }
    return ok;
}

bool rl_orbis_pm4_run(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords)
{
    bool tracked = walk_enter();
    bool complete = run_commands(p, addr, dwords);
    if (tracked)
        walk_leave();
    return complete;
}

void rl_orbis_pm4_submit(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords)
{
    bool tracked = walk_enter();
    bool complete = run_commands(p, addr, dwords);
    if (p->observe_done)
        p->observe_done(complete);
    if (tracked)
        walk_leave();
    if (!complete && !(p->worker && rl_orbis_queue_cancelled())) {
        const char *part = p->error;
        while (strlen(part) > 800) {
            size_t length = 800;
            while (length && part[length - 1] != ';')
                length--;
            if (!length)
                length = 800;
            rl_log(RL_LOG_WARN, "orbis-pm4", "%.*s", (int)length, part);
            part += length;
        }
        if (p->detail[0]) {
            if (part != p->error)
                rl_orbis_pm4_detail(p, "refusals: %s", p->error);
            rl_orbis_stop_private("orbis-pm4", part, p->detail);
        }
        rl_orbis_stop("orbis-pm4", "%s", part);
    }
}
