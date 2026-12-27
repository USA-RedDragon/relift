/**
 * @file srv_dsp.c
 * @brief DSP service (3dbrew DSP Services and ConvertProcessAddressFromDspDram).
 * The two 64K-word banks are ordinary coherent memory on this host; cache
 * maintenance checks the client's mapping but needs no separate copy.
 */
#include "ctrsvc.h"
#include "services.h"
#include "dsp.h"
#include <relift/datacheck.h>
#include <string.h>

static ctr_event *semaphore, *irq;
static enum { EMPTY, LOADED, INIT, TABLE, ACTIVE, FINISHED } phase;
static bool ack;
static uint16_t mask, counter;
static unsigned cursor;

/** @brief Word offsets in the 3dbrew DSP Memory Region order. Placement inside
 * each region is ours; clients obtain it from pipe 2, not a fixed symbol map.
 */
static const uint16_t layout[] = {
    15, 0x8000, 0x8020, 0x8920, 0x89C0, 0x8B40, 0x8BC0, 0x9400, 0x9600,
    0xA000, 0xA400, 0xA800, 0xAC00, 0xB000, 0xB400, 0xB800
};

static uint32_t word(const uint8_t *p)
{
    uint32_t w;
    memcpy(&w, p, sizeof w);
    return rl_guest_order32(w);
}

/** @brief 3dbrew DSP Binary. Layout matching is our inference, not proof,
 * that an upload implements standard audio. No firmware is executed, saved
 * or authenticated. Check segment hashes, then require the ndsp protocol.
 */
static const char *candidate(const uint8_t *p, uint32_t n)
{
    if (n < 0x300 || n > 0x80300 || memcmp(p + 0x100, "DSP1", 4) || word(p + 0x104) != n)
        return "DSP1 magic or size";
    unsigned count = p[0x10E], flags = p[0x10F];
    if (!count || count > 10 || !p[0x108] || !p[0x109] || (flags & ~3u) || !(flags & 1) ||
        word(p + 0x118) || word(p + 0x11C))
        return "DSP1 memory layout, segment count or startup flags";
    if ((flags & 2) && (p[0x10D] != 2 || word(p + 0x110) > 0x10000 - 0x10A || word(p + 0x114) != 0x214))
        return "DSP1 special filter segment";
    bool code = false, data = false;
    for (unsigned i = 0; i < count; i++) {
        const uint8_t *r = p + 0x120 + i * 48;
        uint32_t off = word(r), addr = word(r + 4), size = word(r + 8), kind = r[15];
        uint32_t limit = kind ? 0x10000 : 0x20000;
        if (kind > 2 || !size || (size & 1) || off < 0x300 || off > n || size > n - off ||
            addr >= limit || size / 2 > limit - addr)
            return "DSP1 segment type or bounds";
        for (unsigned page = addr >> 14; page <= (addr + size / 2 - 1) >> 14; page++)
            if (!(p[0x108 + (kind == 2)] & (1u << page)))
                return "DSP1 segment outside RAM mask";
        for (unsigned j = 0; j < i; j++) {
            const uint8_t *q = p + 0x120 + j * 48;
            if ((off < word(q) + word(q + 8) && word(q) < off + size) ||
                ((kind == 2) == (q[15] == 2) && addr < word(q + 4) + word(q + 8) / 2 && word(q + 4) < addr + size / 2))
                return "DSP1 overlapping segments";
        }
        char hex[65];
        rl_data_sha256(p + off, size, hex);
        for (unsigned j = 0; j < 64; j++)
            if (hex[j] != "0123456789abcdef"[(r[16 + j/2] >> (j & 1 ? 0 : 4)) & 15])
                return "DSP1 segment digest";
        code |= kind != 2 && !addr;
        data |= kind == 2;
    }
    return code && data ? NULL : "DSP1 missing entry or data segment";
}

static int load(ctr_call *k)
{
    uint32_t addr, size;
    if (phase != EMPTY || k->r.normal != 3 || !ctr_in_mapped(k, 0, &addr, &size) ||
        size != k->cmd[1] || k->r.mapped[0].perm != CTR_PERM_R || k->cmd[2] != 255 || k->cmd[3] != 255)
        return ctr_unsupported(k, "DSP1 upload descriptor, masks or order");
    const uint8_t *p = (const uint8_t *)ctr_p.vm.base + addr;
    const char *error = candidate(p, size);
    if (error)
        return ctr_unsupported(k, "%s", error);
    char digest[65];
    rl_data_sha256(p, size, digest);
    rl_log(RL_LOG_INFO, "3ds", "DSP1 %s replaced by relift audio mixer", digest);
    phase = LOADED;
    k->cmd[2] = 1;
    ctr_reply(k, CTR_OK, 2);
    ctr_reply_mapped(k, 0);
    return 0;
}

static void detach(void)
{
    if (!irq)
        return;
    for (unsigned i = 0; i < ctr_p.timer_count; i++)
        if (ctr_p.timers[i] == irq) {
            ctr_p.timers[i] = ctr_p.timers[--ctr_p.timer_count];
            break;
        }
    irq->due = 0;
    ctr_obj_unref(&irq->o);
    irq = NULL;
}

static int unload(ctr_call *k)
{
    detach();
    if (semaphore)
        ctr_obj_unref(&semaphore->o);
    semaphore = NULL;
    ack = false;
    phase = EMPTY;
    mask = 0;
    return ctr_reply(k, CTR_OK, 1);
}

static int interrupt(ctr_call *k)
{
    if (k->cmd[0] != 0x150082 || k->cmd[1] != 2 || k->cmd[2] != 2 || k->cmd[3])
        return ctr_unsupported(k, "interrupt other than audio pipe 2");
    if (!k->cmd[4]) {
        detach();
        return ctr_reply(k, CTR_OK, 1);
    }
    if (k->r.handle_count != 1 || k->r.handles[0]->kind != CTR_K_EVENT || k->r.handles[0] == (ctr_obj *)semaphore)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (irq || ctr_p.timer_count >= sizeof ctr_p.timers / sizeof ctr_p.timers[0] || ctr_timers_start())
        return ctr_reply(k, CTR_LIMIT, 1);
    irq = (ctr_event *)k->r.handles[0];
    ctr_obj_ref(&irq->o);
    ctr_p.timers[ctr_p.timer_count++] = irq;
    return ctr_reply(k, CTR_OK, 1);
}

static int write_pipe(ctr_call *k)
{
    uint32_t addr, size;
    if (k->r.normal != 2 || k->cmd[1] != 2 || k->cmd[2] != 4 || !ctr_in_static(k, 1, &addr, &size) ||
        size != 4 || !ctr_mem_ok(addr, 4, false))
        return ctr_unsupported(k, "expected pipe 2 four-byte state request");
    uint16_t state = (uint16_t)ctr_read32(addr);
    if (state == 0 && phase == LOADED) {
        phase = INIT;
        cursor = 0;
        counter = 4;
        for (unsigned i = 0; i < 2; i++)
            memset((uint8_t *)ctr_p.vm.base + 0x1FF50000 + i * 0x20000, 0, 0x8000);
    } else if (state == 1 && phase == ACTIVE) {
        phase = FINISHED;
        ack = true;
    } else {
        return ctr_unsupported(k, "pipe 2 state %u at step %d", state, phase);
    }
    return ctr_reply(k, CTR_OK, 1);
}

static int set_sem(ctr_call *k)
{
    if (k->r.normal != 1 || !irq || k->cmd[1] != 0x4000)
        return ctr_unsupported(k, "audio pipe semaphore or missing IRQ");
    if (phase == INIT) {
        phase = TABLE;
        ctr_event_signal(irq);
    } else if (phase == TABLE && cursor == sizeof layout) {
        phase = ACTIVE;
    } else {
        return ctr_unsupported(k, "audio table semaphore at step %d", phase);
    }
    return ctr_reply(k, CTR_OK, 1);
}

static int set_mask(ctr_call *k)
{
    if (k->r.normal != 1 || k->cmd[1] != 0x2000)
        return ctr_unsupported(k, "non-frame semaphore mask");
    mask = 0x2000;
    return ctr_reply(k, CTR_OK, 1);
}

static int read_pipe(ctr_call *k)
{
    if (phase != TABLE || k->cmd[1] != 2 || k->cmd[2] != 0 || k->r.normal != (k->r.id == 15 ? 2u : 3u))
        return ctr_unsupported(k, "expected audio address table read on pipe 2");
    unsigned n = sizeof layout - cursor;
    if (k->r.id == 15) {
        k->cmd[2] = n;
        return ctr_reply(k, CTR_OK, 2);
    }
    if (k->cmd[3] != (cursor ? 30u : 2u) || !n)
        return ctr_unsupported(k, "expected address count then 15 DSP words");
    n = k->cmd[3];
    uint16_t words[16];
    for (unsigned i = 0; i < n / 2; i++)
        words[i] = rl_guest_order16(layout[cursor / 2 + i]);
    k->cmd[2] = n;
    ctr_reply(k, CTR_OK, k->r.id == 14 ? 1 : 2);
    if (!ctr_reply_static_out(k, 0, words, n))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    cursor += n;
    return 0;
}

static int receive(ctr_call *k)
{
    if (k->r.normal != 1 || k->cmd[1] || (k->r.id == 1 && !ack))
        return ctr_unsupported(k, "expected register 0 shutdown acknowledgement");
    k->cmd[2] = ack;
    if (k->r.id == 1)
        ack = false;
    return ctr_reply(k, CTR_OK, 2);
}

bool ctr_dsp_doorbell(const ctr_event *e) { return e == semaphore; }

const char *ctr_dsp_signal(void)
{
    if (phase != ACTIVE || !mask || !irq || irq->due)
        return "dsp::DSP frame semaphore outside audio handshake";
    uint32_t bank = 0x1FF50000u + (counter & 1) * 0x20000u;
    if ((uint16_t)ctr_read32(bank) != counter)
        return "dsp::DSP frame counter or bank mismatch";
    for (unsigned i = 0; i < 24; i++)
        if (ctr_read32(bank + 64 + 192*i))
            return "dsp::DSP active mixer input";
    counter = counter == 65535 ? 2 : counter + 1;
    irq->due = ctr_deadline(4888000);
    ctr_timers_kick();
    return NULL;
}

static int convert(ctr_call *k)
{
    if (k->r.normal != 1 || k->cmd[1] >= 0x20000)
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    if (phase != EMPTY) {
        unsigned i = 1;
        while (i < 16 && layout[i] != (uint16_t)k->cmd[1])
            i++;
        if (phase != TABLE || cursor != sizeof layout || i == 16)
            return ctr_unsupported(k, "unknown audio shared-memory address or step");
    }
    k->cmd[2] = 0x1FF40000u + 2 * k->cmd[1];
    return ctr_reply(k, CTR_OK, 2);
}

static int cache(ctr_call *k)
{
    if (k->r.handle_count != 1 || k->r.handles[0] != &ctr_p.o)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (k->r.normal != 2 || !ctr_mem_ok(k->cmd[1], k->cmd[2], false))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    return ctr_reply(k, CTR_OK, 1);
}

static int get_event(ctr_call *k)
{
    if (!semaphore)
        semaphore = ctr_event_new(CTR_RESET_ONESHOT);
    if (!semaphore)
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    ctr_obj *obj = &semaphore->o;
    return ctr_reply_handles(k, CTR_OK, 1, &obj, 1);
}

/// coverage:region 3ds/ipc kind=entries prefix=dsp::DSP:
static const ctr_cmd dsp_cmds[] = {
    { 0x0001, "RecvData", receive },
    { 0x0002, "RecvDataIsReady", receive },
    { 0x0007, "SetSemaphore", set_sem },
    { 0x000C, "ConvertProcessAddressFromDspDram", convert },
    { 0x000D, "WriteProcessPipe", write_pipe },
    { 0x000E, "ReadPipe", read_pipe },
    { 0x000F, "GetPipeReadableSize", read_pipe },
    { 0x0010, "ReadPipeIfPossible", read_pipe },
    { 0x0011, "LoadComponent", load },
    { 0x0012, "UnloadComponent", unload },
    { 0x0013, "FlushDataCache", cache },
    { 0x0014, "InvalidateDCache", cache },
    { 0x0015, "RegisterInterruptEvents", interrupt },
    { 0x0016, "GetSemaphoreEventHandle", get_event },
    { 0x0017, "SetSemaphoreMask", set_mask },
};
/// coverage:end

CTR_SERVICE_TABLE(dsp, dsp_cmds)

/// coverage: 3ds/ipc dsp::DSP:*
const ctr_service ctr_srv_dsp = { "dsp::DSP", dsp_handle, dsp_name };