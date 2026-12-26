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
 * ACQUIRE_MEM checks its length and does nothing else, and RELEASE_MEM
 * writes its value at once. Packet layouts are those Mesa emits for gfx10
 * (MIT, facts only): RELEASE_MEM's body is the event control word, the data
 * control word (DST_SEL 17:16, INT_SEL 26:24, DATA_SEL 31:29), the address
 * low and high, the data low and high and the interrupt context id;
 * ACQUIRE_MEM's is CP_COHER_CNTL, the size low and high, the base low and
 * high, the poll interval and GCR_CNTL.
 */
#include "pm4.h"

#include <inttypes.h>

enum {
    RELEASE_MEM = 0x49,
    ACQUIRE_MEM = 0x58,
    RELEASE_MEM_BODY = 7,
    ACQUIRE_MEM_BODY = 7,
    DATA_DISCARD = 0,
    DATA_32 = 1,
    DATA_64 = 2,
    DATA_TIMESTAMP = 3,
    DST_MEM = 0,
    DST_TC_L2 = 1,
};

static bool release_mem(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count != RELEASE_MEM_BODY)
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM with %" PRIu32 " dwords, want %u", k->count, RELEASE_MEM_BODY);
    uint32_t cntl = k->body[1];
    unsigned dst = (cntl >> 16) & 3, intr = (cntl >> 24) & 7, sel = cntl >> 29;
    uint64_t addr = ((uint64_t)k->body[3] << 32) | k->body[2];
    uint64_t value = ((uint64_t)k->body[5] << 32) | k->body[4];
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
    if (n && !p->write(addr, &value, n))
        return rl_orbis_pm4_fail(p, k, "RELEASE_MEM writes %zu bytes at %#" PRIx64 ", which is not mapped", n, addr);
    if (intr) {
        if (!p->cb.interrupt)
            return rl_orbis_pm4_fail(p, k, "RELEASE_MEM interrupt select %u with no interrupt callback", intr);
        if (!p->cb.interrupt(p->cb.user, p, addr, value))
            return rl_orbis_pm4_fail(p, k, "the RELEASE_MEM interrupt failed");
    }
    return true;
}

static bool acquire_mem(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count != ACQUIRE_MEM_BODY)
        return rl_orbis_pm4_fail(p, k, "ACQUIRE_MEM with %" PRIu32 " dwords, want %u", k->count, ACQUIRE_MEM_BODY);
    return true;
}

/** @brief Navi ME: both cache policy bits are defined (AMD PAL PM4_ME_WRITE_DATA). */
static bool write_data(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    return rl_orbis_pm4_write_data(p, k, (15u << 8) | (1u << 16) | (1u << 20) | (3u << 25));
}

/** @brief Direct ME draws only. Register fields follow Mesa gfx103.json
 * (MIT, facts only); sid.h and radv_cmd_buffer.c specify NUM_INSTANCES. */
static bool num_instances(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count != 1 || (k->header & 0xFF))
        return rl_orbis_pm4_fail(p, k, "NUM_INSTANCES with %" PRIu32 " dwords and control %#x", k->count, k->header & 0xFF);
    return rl_orbis_pm4_set(p, RL_PM4_UCONFIG, 0xC24D, k->body, 1);
}

static bool direct_draw(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    bool indexed = k->opcode == RL_PM4_DRAW_INDEX_2;
    const char *name = indexed ? "DRAW_INDEX_2" : "DRAW_INDEX_AUTO";
    if (k->count != (indexed ? 5u : 2u))
        return rl_orbis_pm4_fail(p, k, "%s with %" PRIu32 " dwords", name, k->count);
    if (k->header & 0xFF)
        return rl_orbis_pm4_fail(p, k, "%s unsupported %s", name, k->predicate ? "predicate" : k->compute ? "shader type" : "header control");
    uint32_t init = k->body[k->count - 1];
    if ((init & 3) != (indexed ? 0u : 2u))
        return rl_orbis_pm4_fail(p, k, "%s VGT_DRAW_INITIATOR.SOURCE_SELECT %u", name, init & 3);
    if (init & ~3u) {
        const char *field = init & 12 ? "MAJOR_MODE" : init & 16 ? "SPRITE_EN_R6XX" : init & 32 ? "NOT_EOP" :
                            init & 64 ? "USE_OPAQUE" : init >> 29 ? "REG_RT_INDEX" : "reserved";
        return rl_orbis_pm4_fail(p, k, "%s VGT_DRAW_INITIATOR.%s (%#x)", name, field, init);
    }
    if (!indexed)
        return rl_orbis_pm4_draw_index_auto(p, k);
    if (k->body[2] >> 16)
        return rl_orbis_pm4_fail(p, k, "DRAW_INDEX_2 unsupported INDEX_BASE_HI %#x", k->body[2]);
    if (k->body[3] > k->body[0])
        return rl_orbis_pm4_fail(p, k, "DRAW_INDEX_2 count %u exceeds MAX_SIZE %u", k->body[3], k->body[0]);
    return rl_orbis_pm4_draw_index_2(p, k);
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

/** @brief Mesa gfx103.json VGT_DI_PRIM_TYPE and VGT_INDEX_TYPE_MODE.
 * Check the entire DMA span before the consumer can touch guest memory. */
static bool input_assembly(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_pm4_draw *d)
{
    uint32_t primitive = rl_orbis_pm4_reg(p, 0xC242);
    if (primitive > RL_ORBIS_PRIM_TRIANGLE_STRIP)
        return rl_orbis_pm4_fail(p, k, "unsupported VGT_PRIMITIVE_TYPE %#x", primitive);
    d->primitive = (rl_orbis_primitive)primitive;
    d->instances = rl_orbis_pm4_reg(p, 0xC24D);
    if (d->opcode == RL_PM4_DRAW_INDEX_AUTO) {
        p->index_type_invalid = true;
        return true;
    }
    if (p->index_type_invalid)
        return rl_orbis_pm4_fail(p, k, "VGT_INDEX_TYPE not restored after DRAW_INDEX_AUTO");
    uint32_t type = rl_orbis_pm4_reg(p, 0xC243);
    if (type > 2)
        return rl_orbis_pm4_fail(p, k, "unsupported VGT_INDEX_TYPE %#x", type);
    d->index_stride = type == 0 ? 2 : type == 1 ? 4 : 1;
    if (d->index_addr % d->index_stride)
        return rl_orbis_pm4_fail(p, k, "DRAW_INDEX_2 INDEX_BASE alignment %u", d->index_stride);
    if ((uint64_t)d->count * d->index_stride > (UINT64_C(1) << 48) - d->index_addr)
        return rl_orbis_pm4_fail(p, k, "DRAW_INDEX_2 index address overflow");
    uint32_t restart = rl_orbis_pm4_reg(p, 0xA2A5);
    if (restart)
        return rl_orbis_pm4_fail(p, k, "unsupported VGT_MULTI_PRIM_IB_RESET_EN %#x", restart);
    return true;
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
        [RL_PM4_DISPATCH_DIRECT] = rl_orbis_pm4_dispatch_direct,
        [RL_PM4_DISPATCH_INDIRECT] = rl_orbis_pm4_dispatch_indirect,
        [RL_PM4_DRAW_INDEX_2] = direct_draw,
        [RL_PM4_DRAW_INDEX_AUTO] = direct_draw,
        [0x2F] = num_instances,
        [RL_PM4_WRITE_DATA] = write_data,
        [RL_PM4_INDIRECT_BUFFER] = rl_orbis_pm4_indirect_buffer,
        [RELEASE_MEM] = release_mem,
        [ACQUIRE_MEM] = acquire_mem,
        [RL_PM4_SET_CONTEXT_REG] = rl_orbis_pm4_set_context_reg,
        [RL_PM4_SET_SH_REG] = rl_orbis_pm4_set_sh_reg,
        [RL_PM4_SET_UCONFIG_REG] = uconfig,
        [0x7A] = uconfig,
    },
};
