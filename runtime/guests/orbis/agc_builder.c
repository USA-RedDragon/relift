#include "hle_handlers.h"
#include "orbis_int.h"

static uint64_t append_dcb(uint64_t dcb, const uint32_t *words, size_t bytes, const char *name)
{
    uint64_t limits[4];
    if (!dcb || !rl_orbis_guest_accessible(dcb, sizeof limits, RL_VM_R) || !rl_orbis_read(dcb, limits, sizeof limits))
        rl_orbis_stop("orbis-agc", "%s: unreadable command buffer builder", name);
    uint64_t at = limits[2];
    if (!limits[0] || (at & 3) || at < limits[0] || limits[1] < limits[3] || at > limits[3] || limits[3] - at < bytes)
        rl_orbis_stop("orbis-agc", "%s: invalid builder cursor or overflow callback required", name);
    uint64_t next = at + bytes;
    if (!rl_orbis_guest_accessible(at, bytes, RL_VM_W) || !rl_orbis_guest_accessible(dcb + 16, sizeof next, RL_VM_W) ||
        !rl_orbis_write(at, words, bytes) || !rl_orbis_write(dcb + 16, &next, sizeof next))
        rl_orbis_stop("orbis-agc", "%s: command buffer write is unavailable", name);
    return at;
}

/** @brief Appends the observed GFX10 NUM_INSTANCES packet.
 * obSCEne de5efc40 report-20261013-172400.log:23422-23426.
 */
uint64_t h_sceAgcDcbSetNumInstances(rl_orbis_call *k)
{
    uint32_t words[] = { 0xc0002f00u, (uint32_t)k->a[1] };
    return append_dcb(k->a[0], words, sizeof words, "sceAgcDcbSetNumInstances");
}

/** @brief Appends the observed GFX10 INDEX_BASE packet.
 * obSCEne de5efc40 report-20261013-172400.log:23331-23336.
 */
uint64_t h_sceAgcDcbSetIndexBuffer(rl_orbis_call *k)
{
    if (k->a[1] > UINT32_MAX)
        rl_orbis_stop("orbis-agc", "sceAgcDcbSetIndexBuffer: unmeasured upper address word");
    uint32_t words[] = { 0xc0012600u, (uint32_t)k->a[1], 0 };
    return append_dcb(k->a[0], words, sizeof words, "sceAgcDcbSetIndexBuffer");
}

/** @brief Appends the observed GFX10 INDEX_BUFFER_SIZE packet.
 * obSCEne de5efc40 report-20261013-172400.log:23382-23386,23521-23537.
 */
uint64_t h_sceAgcDcbSetIndexCount(rl_orbis_call *k)
{
    uint32_t words[] = { 0xc0001300u, (uint32_t)k->a[1] };
    return append_dcb(k->a[0], words, sizeof words, "sceAgcDcbSetIndexCount");
}

/** @brief Appends the GFX10 parser-stall packet without interpreting it.
 * obSCEne de5efc40 report-20261013-172400.log:25014-25030.
 */
uint64_t h_sceAgcDcbStallCommandBufferParser(rl_orbis_call *k)
{
    uint32_t words[] = { 0xc0004200u, 0 };
    return append_dcb(k->a[0], words, sizeof words, "sceAgcDcbStallCommandBufferParser");
}

uint64_t h_sceAgcDcbStallCommandBufferParserGetSize(rl_orbis_call *k)
{
    (void)k;
    return 2 * sizeof(uint32_t);
}

static uint64_t append_packed_register(rl_orbis_call *k, uint32_t header, uint32_t limit, const char *name)
{
    uint32_t offset = (uint32_t)k->a[1];
    if (offset >= limit)
        rl_orbis_stop("orbis-agc", "%s: unsupported register offset", name);
    uint32_t words[] = { header, offset, (uint32_t)(k->a[1] >> 32) };
    return append_dcb(k->a[0], words, sizeof words, name);
}

/** @brief Writes the observed packed offset/value as SET_CONTEXT_REG.
 * obSCEne de5efc40 report-20261013-172400.log:23225-23229.
 */
uint64_t h_sceAgcDcbSetCxRegisterDirect(rl_orbis_call *k)
{
    return append_packed_register(k, 0xc0016900u, 0x2000u, "sceAgcDcbSetCxRegisterDirect");
}

/** @brief Writes the observed packed offset/value as SET_UCONFIG_REG.
 * obSCEne de5efc40 report-20261013-172400.log:23232-23236.
 */
uint64_t h_sceAgcDcbSetUcRegisterDirect(rl_orbis_call *k)
{
    return append_packed_register(k, 0xc0017900u, 0x4000u, "sceAgcDcbSetUcRegisterDirect");
}

/** @brief Copies the observed contiguous value array into a SET_SH_REG packet.
 * obSCEne de5efc40 report-20261013-172400.log:23239-23244.
 */
uint64_t h_sceAgcCbSetShRegisterRangeDirect(rl_orbis_call *k)
{
    enum { SH_REGS = 0x400 };
    uint32_t offset = (uint32_t)k->a[1], count = (uint32_t)k->a[3];
    if (offset >= SH_REGS || !count || count > SH_REGS - offset)
        rl_orbis_stop("orbis-agc", "sceAgcCbSetShRegisterRangeDirect: unsupported register range");
    uint32_t words[SH_REGS + 2] = { 0xc0007600u | (count << 16), offset };
    size_t bytes = (size_t)count * sizeof words[0];
    uint64_t src = k->a[2];
    if (!src || !rl_orbis_guest_accessible(src, bytes, RL_VM_R) || !rl_orbis_read(src, words + 2, bytes))
        rl_orbis_stop("orbis-agc", "sceAgcCbSetShRegisterRangeDirect: unreadable register values");
    return append_dcb(k->a[0], words, bytes + 2 * sizeof words[0], "sceAgcCbSetShRegisterRangeDirect");
}
