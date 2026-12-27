#include "hle_handlers.h"
#include "orbis_int.h"
#include "wave_report.h"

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

/** @brief Emits the empty forms from obSCEne de5efc40 agc.c:22425-22432.
 * The second probe supplies 0x1000; it is not a Boolean input.
 */
static uint64_t append_empty_indirect_regs(rl_orbis_call *k, uint32_t header, const char *name)
{
    uint64_t selector = k->a[1];
    if ((selector != 0 && selector != 0x1000) || (uint32_t)k->a[2])
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured indirect register selector or populated table");
    uint32_t packet[] = { header, (uint32_t)selector, 0, 0x80000000u, 0 };
    return append_dcb(k->a[0], packet, sizeof packet, name);
}

/** @brief The empty five-word form observed in obSCEne de5efc40,
 * report-20261013-172400.log:24642-24653.
 */
uint64_t h_sceAgcDcbSetCxRegistersIndirect(rl_orbis_call *k)
{
    return append_empty_indirect_regs(k, 0xc0039f00u, "sceAgcDcbSetCxRegistersIndirect");
}

/** @brief The empty five-word form observed in obSCEne de5efc40,
 * report-20261013-172400.log:24775-24788.
 */
uint64_t h_sceAgcDcbSetShRegistersIndirect(rl_orbis_call *k)
{
    return append_empty_indirect_regs(k, 0xc0036300u, "sceAgcDcbSetShRegistersIndirect");
}

/** @brief The empty five-word form observed in obSCEne de5efc40,
 * report-20261013-172400.log:24796-24809.
 */
uint64_t h_sceAgcDcbSetUcRegistersIndirect(rl_orbis_call *k)
{
    return append_empty_indirect_regs(k, 0xc0036400u, "sceAgcDcbSetUcRegistersIndirect");
}

static void read_indirect_packet(uint64_t at, uint32_t header, uint32_t packet[5], const char *name)
{
    const size_t bytes = 5 * sizeof packet[0];
    if (!at || (at & 3) || !rl_orbis_guest_accessible(at, bytes, RL_VM_R) || !rl_orbis_read(at, packet, bytes))
        rl_orbis_stop("orbis-agc", "%s: unreadable indirect register packet", name);
    if (packet[0] != header || (packet[1] & 3u) || packet[3] != 0x80000000u)
        rl_orbis_stop("orbis-agc", "%s: unsupported indirect register packet form", name);
}

static uint64_t patch_indirect_address(rl_orbis_call *k, uint32_t header, const char *name)
{
    uint64_t at = k->a[0], address = k->a[1];
    uint32_t packet[5];
    read_indirect_packet(at, header, packet, name);
    if ((address & 3) || address >> 48)
        rl_orbis_stop("orbis-agc", "%s: unsupported indirect register address", name);
    uint32_t value[] = { (uint32_t)address, (uint32_t)(address >> 32) };
    if (!rl_orbis_guest_accessible(at + 4, sizeof value, RL_VM_W) || !rl_orbis_write(at + 4, value, sizeof value))
        rl_orbis_stop("orbis-agc", "%s: indirect register address is not writable", name);
    return 0;
}

/** @brief Patch only the measured directly addressed Cx packet fields.
 * obSCEne de5efc40 report-20261013-172400.log:19460-19466,25036-25045.
 */
uint64_t h_sceAgcSetCxRegIndirectPatchSetAddress(rl_orbis_call *k)
{
    return patch_indirect_address(k, 0xc0039f00u, "sceAgcSetCxRegIndirectPatchSetAddress");
}

/** @brief Patch only the measured directly addressed Uc packet fields.
 * obSCEne de5efc40 report-20261013-172400.log:25092-25101.
 */
uint64_t h_sceAgcSetUcRegIndirectPatchSetAddress(rl_orbis_call *k)
{
    return patch_indirect_address(k, 0xc0036400u, "sceAgcSetUcRegIndirectPatchSetAddress");
}

static uint64_t patch_indirect_add_one(rl_orbis_call *k, uint32_t header, const char *name)
{
    uint64_t at = k->a[0];
    uint32_t packet[5];
    read_indirect_packet(at, header, packet, name);
    if ((uint32_t)k->a[1] != 1 || packet[4] >= 0x3fffu)
        rl_orbis_stop("orbis-agc", "%s: unmeasured register count increment or count overflow", name);
    uint32_t count = packet[4] + 1;
    if (!rl_orbis_guest_accessible(at + 16, sizeof count, RL_VM_W) || !rl_orbis_write(at + 16, &count, sizeof count))
        rl_orbis_stop("orbis-agc", "%s: indirect register count is not writable", name);
    return 0;
}

/** @brief Increment the Cx register count by the observed one entry.
 * obSCEne de5efc40 report-20261013-172400.log:19447-19471.
 */
uint64_t h_sceAgcSetCxRegIndirectPatchAddRegisters(rl_orbis_call *k)
{
    return patch_indirect_add_one(k, 0xc0039f00u, "sceAgcSetCxRegIndirectPatchAddRegisters");
}

/** @brief Increment the Uc register count by the observed one entry.
 * obSCEne de5efc40 report-20261013-172400.log:25077-25088.
 */
uint64_t h_sceAgcSetUcRegIndirectPatchAddRegisters(rl_orbis_call *k)
{
    return patch_indirect_add_one(k, 0xc0036400u, "sceAgcSetUcRegIndirectPatchAddRegisters");
}

enum { ACQUIRE_DWORDS = 8 };

static uint64_t append_acquire(rl_orbis_call *k, uint32_t control, const char *name)
{
    uint32_t packet[ACQUIRE_DWORDS] = { 0xc0065800u, 0, 0, 0, 0, 0, 0, control };
    return append_dcb(k->a[0], packet, sizeof packet, name);
}

/** @brief The observed zero-range ACB barrier, including the GCR selector.
 * obSCEne de5efc40 agc.c:22425-22432, report-20261013-172400.log:23581-23597.
 * The selector and a4 use 32-bit caller writes; a2 and a3 have full-width writes.
 * R9 is not consumed by this wrapper; its role is not measured.
 */
uint64_t h_sceAgcAcbAcquireMem(rl_orbis_call *k)
{
    const char *name = "sceAgcAcbAcquireMem";
    uint32_t selector = (uint32_t)k->a[1];
    if ((selector != 0 && selector != 0x1000) || k->a[2] || k->a[3] || (uint32_t)k->a[4])
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured cache control, memory range or poll interval");
    return append_acquire(k, selector, name);
}

/** @brief The observed zero-range DCB barrier; selectors 0 and 0x1000 emit the same packet.
 * obSCEne de5efc40 report-20261013-172400.log:23675-23691,24168-24174.
 */
uint64_t h_sceAgcDcbAcquireMem(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbAcquireMem";
    uint64_t sp = k->c->r[RL_X64_RSP];
    uint32_t poll;
    if (!sp || sp > UINT64_MAX - 8 || !rl_orbis_guest_accessible(sp + 8, sizeof poll, RL_VM_R) ||
        !rl_orbis_read(sp + 8, &poll, sizeof poll))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unreadable poll interval argument");
    uint64_t selector = k->a[1];
    if ((selector != 0 && selector != 0x1000) || (uint32_t)k->a[2] || (uint32_t)k->a[3] || k->a[4] || k->a[5] || poll)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured engine, cache control, memory range or poll interval");
    return append_acquire(k, 0, name);
}

uint64_t h_sceAgcAcbAcquireMemGetSize(rl_orbis_call *k)
{
    (void)k;
    return ACQUIRE_DWORDS * sizeof(uint32_t);
}

uint64_t h_sceAgcDcbAcquireMemGetSize(rl_orbis_call *k)
{
    (void)k;
    return ACQUIRE_DWORDS * sizeof(uint32_t);
}

/** @brief Emits the measured release event without a destination, payload or interrupt.
 * obSCEne de5efc40 report-20261013-172400.log:23924-24022 measures inputs through a11.
 * Direct call sites suggest 32-bit a2 through a4. The observed a5 and a7 span both
 * dwords; the other stack widths are unverified, so the baseline checks full slots.
 */
uint64_t h_sceAgcCbReleaseMem(rl_orbis_call *k)
{
    const char *name = "sceAgcCbReleaseMem";
    uint64_t sp = k->c->r[RL_X64_RSP], extra[6];
    if (!sp || sp > UINT64_MAX - 8 || !rl_orbis_guest_accessible(sp + 8, sizeof extra, RL_VM_R) ||
        !rl_orbis_read(sp + 8, extra, sizeof extra))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unreadable stack arguments");
    for (unsigned i = 0; i < sizeof extra / sizeof extra[0]; ++i)
        if (extra[i])
            rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported release payload or interrupt");
    uint32_t event = (uint32_t)k->a[1];
    if ((event != 0 && event != 1 && event != 0x2b) ||
        (uint32_t)k->a[2] || (uint32_t)k->a[3] || (uint32_t)k->a[4] || k->a[5])
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported release event, cache control or destination");
    uint32_t packet[8] = { 0xc0064900u, 0x500u | event };
    return append_dcb(k->a[0], packet, sizeof packet, name);
}

static uint64_t append_event(rl_orbis_call *k, uint32_t event, const char *name)
{
    uint32_t packet[2] = { 0xc0004600u, event };
    return append_dcb(k->a[0], packet, sizeof packet, name);
}

/** @brief Emits the measured legacy-pipeline event, not other DCB event forms.
 * obSCEne de5efc40 report-20261013-172400.log:23417-23420.
 */
uint64_t h_sceAgcDcbEventWrite(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbEventWrite";
    if ((uint32_t)k->a[1] != 0x3e || (uint32_t)k->a[2])
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured event or event control");
    return append_event(k, 0x3e, name);
}

/** @brief Emits only the zero event recorded in the ACB probe.
 * obSCEne de5efc40 agc.c:22425-22432, report-20261013-172400.log:24292-24303.
 */
uint64_t h_sceAgcAcbEventWrite(rl_orbis_call *k)
{
    const char *name = "sceAgcAcbEventWrite";
    uint32_t selector = (uint32_t)k->a[1];
    if ((selector != 0 && selector != 0x1000) || (uint32_t)k->a[2])
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured event or event control");
    return append_event(k, 0, name);
}

uint64_t h_sceAgcAcbEventWriteGetSize(rl_orbis_call *k)
{
    (void)k;
    return 2 * sizeof(uint32_t);
}

/** @brief Emits the observed DCB write encodings without inferring other control combinations.
 * obSCEne de5efc40 report-20261013-172400.log:24882-24901.
 */
uint64_t h_sceAgcDcbWriteData(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbWriteData";
    uint64_t sp = k->c->r[RL_X64_RSP], flags[2];
    if (!sp || sp > UINT64_MAX - 8 || !rl_orbis_guest_accessible(sp + 8, sizeof flags, RL_VM_R) ||
        !rl_orbis_read(sp + 8, flags, sizeof flags))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unreadable stack arguments");
    unsigned first = (uint8_t)k->a[1], second = (uint8_t)k->a[2], count = (uint32_t)k->a[5];
    unsigned increment = (uint8_t)flags[0], confirm = (uint8_t)flags[1];
    uint64_t addr = k->a[3];
    uint32_t control;
    if (!increment && first == 4 && second == 0 && !addr && count == 1 && confirm <= 1)
        control = 0x00000200u | (confirm << 20);
    else if (!increment && first == 4 && second == 2 && count == 1 && confirm == 1)
        control = 0x04021000u;
    else if (!increment && first == 1 && second == 3 && count == 2 && !confirm)
        control = 0x46000000u;
    else
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured write control or count");
    uint32_t packet[6] = { 0xc0023700u + (count << 16), control, (uint32_t)addr, (uint32_t)(addr >> 32) };
    size_t bytes = count * sizeof packet[0];
    if (!k->a[4] || !rl_orbis_guest_accessible(k->a[4], bytes, RL_VM_R) || !rl_orbis_read(k->a[4], packet + 4, bytes))
        rl_orbis_stop("orbis-agc", "%s: unreadable write payload", name);
    return append_dcb(k->a[0], packet, bytes + 4 * sizeof packet[0], name);
}

/** @brief Returns the measured byte count for zero, one or two data words.
 * obSCEne de5efc40 report-20261013-172400.log:24878-24880.
 */
uint64_t h_sceAgcDcbWriteDataGetSize(rl_orbis_call *k)
{
    uint32_t count = (uint32_t)k->a[0];
    if (count > 2)
        rl_orbis_stop_import_args(k->a, "orbis-agc", "sceAgcDcbWriteDataGetSize", "unmeasured data word count");
    return (4 + count) * sizeof(uint32_t);
}

/** @brief Writes the three measured group dimensions to a baseline dispatch packet.
 * obSCEne de5efc40 report-20261013-172400.log:24374-24444 shows that independently varying R8
 * or R9 leaves the packet unchanged. The four-input shape is inferred from direct call sites.
 */
uint64_t h_sceAgcCbDispatch(rl_orbis_call *k)
{
    uint32_t packet[] = { 0xc0031500u, (uint32_t)k->a[1], (uint32_t)k->a[2], (uint32_t)k->a[3], 0x41 };
    uint64_t at = append_dcb(k->a[0], packet, sizeof packet, "sceAgcCbDispatch");
    rl_orbis_wave_replacement(at, RL_ORBIS_WAVE_DIRECT, k->a);
    return at;
}

/** @brief Appends the measured automatic-index draw form.
 * obSCEne de5efc40 agc.c:4355-4383, report-20261013-172400.log:23247-23251.
 */
uint64_t h_sceAgcDcbDrawIndexAuto(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbDrawIndexAuto";
    uint32_t initiator = (uint32_t)k->a[2];
    if (initiator != 2)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured automatic-index draw initiator");
    uint32_t packet[] = { 0xc0012d00u, (uint32_t)k->a[1], initiator };
    return append_dcb(k->a[0], packet, sizeof packet, name);
}

/** @brief Appends the measured DCB indirect dispatch using the current SET_BASE.
 * obSCEne de5efc40 agc.c:22425-22432,23865-23874 and report-20261013-172400.log:24491-24502.
 * Direct call sites show a 32-bit offset and no setup of trailing arguments.
 */
uint64_t h_sceAgcDcbDispatchIndirect(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbDispatchIndirect";
    uint32_t offset = (uint32_t)k->a[1];
    if (offset != 0 && offset != 0x1000)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured indirect dispatch offset");
    uint32_t packet[] = { 0xc0011600u, offset, 0x41 };
    uint64_t at = append_dcb(k->a[0], packet, sizeof packet, name);
    rl_orbis_wave_replacement(at, RL_ORBIS_WAVE_GFX_INDIRECT, k->a);
    return at;
}

/** @brief Emits the ACB dispatch form measured in obSCEne de5efc40 report-20261013-172400.log:24269-24284.
 * The record layout is AMD PAL c5e80007 PM4_MEC_DISPATCH_INDIRECT. Direct call sites substantiate
 * a full-width address in a1; the native probe measures the packet and zero-control initiator.
 */
uint64_t h_sceAgcAcbDispatchIndirect(rl_orbis_call *k)
{
    const char *name = "sceAgcAcbDispatchIndirect";
    uint64_t address = k->a[1];
    if (address & 3)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unaligned indirect dispatch address");
    uint32_t packet[] = { 0xc0021600u, (uint32_t)address, (uint32_t)(address >> 32), 0x41 };
    uint64_t at = append_dcb(k->a[0], packet, sizeof packet, name);
    rl_orbis_wave_replacement(at, RL_ORBIS_WAVE_MEC_INDIRECT, k->a);
    return at;
}
