/**
 * @file srv_dsp.c
 * @brief DSP service (3dbrew DSP Services and ConvertProcessAddressFromDspDram).
 * The two 64K-word banks are ordinary coherent memory on this host; cache
 * maintenance checks the client's mapping but needs no separate copy.
 */
#include "ctrsvc.h"
#include "services.h"
#include "dsp.h"
#include "gsp.h"
#include <relift/datacheck.h>
#include <relift/teak/dispatch.h>
#include <stdlib.h>
#include <string.h>

static ctr_event *semaphore, *irq;
static ctr_event *pipe_irq[8];
static enum { EMPTY, LIFTED, LOADED, INIT, TABLE, ACTIVE, FINISHED } phase;
static bool pipes, pending;
static uint32_t clock_owner;

enum { DSP_ARM_QUANTUM = 1024, DSP_SLICE = 4 };
static void detach(void);
static uint16_t pipe_base;
static uint16_t mask, counter;
static unsigned cursor;
static rl_teak_cpu cpu;
static const rl_teak_image *image;
static uint16_t program[0x20000];

/** @brief ARM11 FCRAM (3dbrew Memory layout), through the process's linear
 * mapping. AHBM addresses are bytes, not DSP RAM word indices. */
static bool fcram(void *opaque, bool write, uint32_t pa, unsigned width, uint32_t *value)
{
    (void)opaque;
    if ((width != 1 && width != 2 && width != 4) || (pa & (width - 1)))
        return false;
    uint32_t va = ctr_linear_from_phys(pa, width);
    if (!va)
        return false;
    uint32_t word_le = write ? rl_guest_order32(*value) : 0;
    if (write)
        return ctr_write(va, &word_le, width);
    if (!ctr_read(va, &word_le, width))
        return false;
    *value = rl_guest_order32(word_le);
    return true;
}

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

const rl_3ds_dsp *ctr_dsp_identify(const uint8_t *upload, uint32_t size)
{
    if (!ctr_p.uploads || size < 0x300 || size > 0x80300)
        return NULL;
    char digest[65];
    rl_data_sha256(upload, size, digest);
    for (const rl_3ds_dsp *p = ctr_p.uploads; p->digest; ++p)
        if (p->size == size && !strcmp(digest, p->digest))
            return p;
    return NULL;
}

static bool pipe_notice_ready(void)
{
    const rl_teak_mailbox *reply = &cpu.apbp.to_host;
    return pipes && (reply->full & 4) && (reply->semaphore & 0x8000);
}

static const char *take_pipe_notice(const int16_t *pcm, unsigned frames)
{
    rl_teak_mailbox *reply = &cpu.apbp.to_host;
    uint16_t slot = 0;
    rl_teak_mailbox_recv(reply, 2, &slot);
    rl_teak_mailbox_clear(reply, 0x8000);
    if (slot >= 16)
        return "DSP1 invalid notification slot";
    if (frames) {
        const char *error = ctr_dsp_output(pcm, frames);
        if (error)
            return error;
    }
    if (slot && !(slot & 1)) {
        pending = false;
        if (pipe_irq[slot / 2])
            ctr_event_signal(pipe_irq[slot / 2]);
    }
    return NULL;
}

/** @brief A pipe notification ends the slice, not a presumed clock ratio.
 * Batch at most one libctru NDSP buffer per write. Raw components without
 * the pipe protocol still yield at the first complete stereo pair. */
static const char *advance(void)
{
    pending = false;
    int16_t pcm[320];
    unsigned frames = 0;
    for (unsigned i = 0; i < 65536; ++i) {
        const char *error = rl_teak_step(&cpu, image);
        if (error)
            return error;
        if (rl_teak_audio(&cpu, 0, pcm + 2 * frames)) {
            if (!pipes)
                return ctr_dsp_output(pcm, 1);
            if (++frames == 160) {
                error = ctr_dsp_output(pcm, frames);
                if (error)
                    return error;
                frames = 0;
            }
        }
        if (pipe_notice_ready())
            return take_pipe_notice(pcm, frames);
    }
    if (frames) {
        const char *error = ctr_dsp_output(pcm, frames);
        if (error)
            return error;
    }
    return pipes ? "DSP1 instruction budget before pipe notification" :
                   "DSP1 instruction budget before BTDMP0 stereo pair";
}

/** @brief 3dbrew DSP Binary: three acknowledgements, then the DSP data
 * word address of the pipe descriptors on reply channel 2. */
static const char *startup(void)
{
    unsigned next = 0;
    for (unsigned i = 0; i < 65536; ++i) {
        const char *error = rl_teak_step(&cpu, image);
        if (error)
            return error;
        uint16_t reply;
        if (!rl_teak_mailbox_recv(&cpu.apbp.to_host, next < 3 ? next : 2, &reply))
            continue;
        if (next == 3) {
            if (reply > 0x10000u - 16u * 5u)
                return "DSP1 pipe descriptor table range";
            if (irq) {
                pipe_irq[2] = irq;
                ctr_obj_ref(&irq->o);
                detach();
            }
            pipes = true;
            pipe_base = reply;
            return NULL;
        }
        if (reply != 1)
            return "DSP1 startup acknowledgement";
        ++next;
    }
    return "DSP1 startup reply budget";
}

/** @brief Only immutable copies that match a fully validated import reach
 * here. The component supplies initial data, never native code pointers. */
static const char *start_component(const uint8_t *p, uint32_t n)
{
    const rl_3ds_dsp *selected = ctr_dsp_identify(p, n);
    if (!selected)
        return "DSP1 upload not found at import or changed";
    if (memcmp(p + 0x100, "DSP1", 4) || word(p + 0x104) != n || !p[0x10e] || p[0x10e] > 10)
        return "DSP1 header";
    if (selected->invalid)
        return selected->reason ? selected->reason : "DSP1 invalid layout";
    unsigned flags = p[0x10f];
    if (selected->reason || !selected->image) {
        bool data = false;
        for (unsigned i = 0; i < p[0x10e]; ++i)
            data |= p[0x12f + 48 * i] == 2;
        if ((flags != 1 && flags != 3) || !data)
            return selected->reason ? selected->reason : "DSP1 unsupported startup handshake";
        if (!selected->reported || !*selected->reported) {
            rl_log(RL_LOG_INFO, "3ds", "DSP1 upload %zu uses relift audio mixer: %s",
                   (size_t)(selected - ctr_p.uploads), selected->reason ? selected->reason : "standard handshake");
            if (selected->reported)
                *selected->reported = 1;
        }
        phase = LOADED;
        return NULL;
    }
    if ((flags && flags != 1 && flags != 3) || RL_HOST_BE)
        return "DSP1 unsupported startup flags or data byte order";
    uint16_t *data = (uint16_t *)((uint8_t *)ctr_p.vm.base + 0x1ff40000u);
    memset(program, 0, sizeof program);
    for (unsigned i = 0; i < 8; ++i)
        if (p[0x109] & (1u << i))
            memset(data + i * 0x4000, 0, 0x8000);
    for (unsigned i = 0; i < p[0x10e]; ++i) {
        const uint8_t *seg = p + 0x120 + 48 * i;
        uint32_t off = word(seg), dest = word(seg + 4), size = word(seg + 8);
        uint32_t limit = seg[15] ? 0x10000 : 0x20000;
        if (seg[15] > 2 || off < 0x300 || off > n || !size || (size & 1) || size > n - off ||
            dest >= limit || size / 2 > limit - dest)
            return "DSP1 segment bounds";
        memcpy((seg[15] == 2 ? data : program) + dest, p + off, size);
    }
    if (flags == 3) {
        uint32_t dest = word(p + 0x110);
        if (p[0x10d] != 2 || dest > 0x10000 - 0x10a || word(p + 0x114) != 0x214)
            return "DSP1 special segment";
        /** CFG block 0x70000 is unavailable; DSP Binary specifies zero fill. */
        memset(data + dest, 0, 0x214);
    }
    cpu = (rl_teak_cpu){ .program = program, .program_words = 0x20000, .immutable_program = true,
                         .data = data, .data_words = 0x20000, .dma = { .bus = fcram } };
    if (selected->reported && !*selected->reported) {
        rl_log(RL_LOG_INFO, "3ds", "DSP1 upload %zu uses lifted Teak: %s",
               (size_t)(selected - ctr_p.uploads), flags ? "emitted pipe program" : "emitted direct program");
        *selected->reported = 1;
    }
    image = selected->image;
    const char *error = flags ? startup() : advance();
    if (!error)
        phase = LIFTED;
    return error;
}

void rl_3ds_dsp_quantum(rl_ctx *c)
{
    ctr_thread *t = ctr_self(c);
    t->dsp_work_left = UINT32_MAX;
    ctr_lock();
    if (ctr_p.exiting)
        ctr_park();
    if (phase == LIFTED && clock_owner == t->id) {
        t->dsp_work_left = DSP_ARM_QUANTUM;
        for (unsigned i = 0; i < DSP_SLICE; ++i) {
            const char *error = rl_teak_step(&cpu, image);
            int16_t pair[2];
            if (!error && rl_teak_audio(&cpu, 0, pair))
                error = ctr_dsp_output(pair, 1);
            if (!error && pipe_notice_ready())
                error = take_pipe_notice(NULL, 0);
            if (error) {
                uint32_t code = rl_stop_code(NULL, "3ds", "DSP1 guest-work slice: %s", error);
                ctr_process_exit(code);
                ctr_park();
            }
        }
    }
    ctr_unlock();
}

static int load(ctr_call *k)
{
    uint32_t addr, size;
    if (phase != EMPTY || k->r.normal != 3 || !ctr_in_mapped(k, 0, &addr, &size) ||
        size != k->cmd[1] || k->r.mapped[0].perm != CTR_PERM_R || k->cmd[2] != 255 || k->cmd[3] != 255)
        return ctr_unsupported(k, "DSP1 upload descriptor, masks or order");
    if (size < 0x300 || size > 0x80300)
        return ctr_unsupported(k, "DSP1 upload size");
    uint8_t *copy = malloc(size);
    if (!copy)
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    memcpy(copy, (const uint8_t *)ctr_p.vm.base + addr, size);
    const char *error = start_component(copy, size);
    free(copy);
    if (error)
        return ctr_unsupported(k, "%s", error);
    if (phase == LIFTED && k->t) {
        clock_owner = k->t->id;
        k->t->dsp_work_left = DSP_ARM_QUANTUM;
    }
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
    for (unsigned i = 0; i < 8; ++i) {
        if (pipe_irq[i])
            ctr_obj_unref(&pipe_irq[i]->o);
        pipe_irq[i] = NULL;
    }
    image = NULL;
    if (k->t && clock_owner == k->t->id)
        k->t->dsp_work_left = UINT32_MAX;
    pipes = pending = false;
    cpu = (rl_teak_cpu){0};
    ctr_dsp_close();
    if (semaphore)
        ctr_obj_unref(&semaphore->o);
    semaphore = NULL;
    phase = EMPTY;
    mask = 0;
    return ctr_reply(k, CTR_OK, 1);
}

static int interrupt(ctr_call *k)
{
    if (pipes && k->cmd[0] == 0x150082 && k->cmd[1] == 2 && k->cmd[2] < 8 && !k->cmd[3]) {
        ctr_event **target = &pipe_irq[k->cmd[2]];
        if (!k->cmd[4]) {
            if (*target)
                ctr_obj_unref(&(*target)->o);
            *target = NULL;
            return ctr_reply(k, CTR_OK, 1);
        }
        if (k->r.handle_count != 1 || k->r.handles[0]->kind != CTR_K_EVENT ||
            k->r.handles[0] == (ctr_obj *)semaphore)
            return ctr_reply(k, CTR_INVALID_HANDLE, 1);
        unsigned count = 0;
        for (unsigned i = 0; i < 8; ++i)
            count += pipe_irq[i] != NULL;
        if (*target || count >= 6)
            return ctr_reply(k, 0xc860a7ffu, 1);
        *target = (ctr_event *)k->r.handles[0];
        ctr_obj_ref(&(*target)->o);
        return ctr_reply(k, CTR_OK, 1);
    }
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

/** @brief ARM11/DSP pipe ABI: two five-word descriptors per pipe, even
 * for DSP output. Cursors are byte offsets with a wrap parity bit. */
static int transfer(ctr_call *k, bool write)
{
    bool query = k->r.id == 15;
    if (ctr_ipc_translate(k->cmd[0]) != (write ? 2u : 0u))
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    if (k->r.normal != (write || query ? 2u : 3u) || k->cmd[1] >= 8 || (!write && k->cmd[2]))
        return ctr_unsupported(k, "DSP1 pipe descriptor");
    unsigned slot = 2 * k->cmd[1] + write;
    uint16_t *desc = cpu.data + pipe_base + 5 * slot;
    unsigned cap = desc[1], rd = desc[2] & 0x7fff, wr = desc[3] & 0x7fff;
    bool wrap = ((desc[2] ^ desc[3]) & 0x8000) != 0;
    if ((desc[4] & 255) != slot || cap > 0x8000 || rd >= cap || wr >= cap ||
        (wrap ? wr > rd : rd > wr))
        return ctr_unsupported(k, "DSP1 invalid pipe ring");
    unsigned used = wr + (wrap ? cap : 0) - rd;
    if (query) {
        k->cmd[2] = used;
        return ctr_reply(k, CTR_OK, 2);
    }
    unsigned n = k->cmd[write ? 2 : 3];
    if (write ? n > cap - used : n > used) {
        if (k->r.id != 16)
            return ctr_unsupported(k, "DSP1 blocking pipe transfer");
        n = 0;
    }
    uint8_t *ring = (uint8_t *)(cpu.data + desc[0]);
    unsigned pos = write ? wr : rd;
    uint16_t *cursor_word = &desc[write ? 3 : 2];
    uint16_t next = (uint16_t)((*cursor_word & 0x8000) ^ (pos + n >= cap ? 0x8000 : 0));
    next |= (uint16_t)((pos + n) % cap);
    uint8_t buffer[0x8000], saved[0x8000];
    uint32_t addr = 0, size;
    if (write) {
        if (!ctr_in_static(k, 1, &addr, &size) || size != n || (k->cmd[3] & 0x3fff) != 0x402)
            return ctr_reply(k, CTR_WRONG_ARG, 1);
        if (!ctr_read(addr, buffer, n))
            return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    } else {
        uint32_t d = ctr_read32(k->t->tls + 0x180);
        addr = ctr_read32(k->t->tls + 0x184);
        if ((d & 0x3fff) != 2 || (d >> 14) < n)
            return ctr_reply(k, CTR_WRONG_ARG, 1);
        if (n && !ctr_mem_ok(addr, n, true))
            return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    }
    if (n) {
        if (!rl_teak_send(&cpu, 2, (uint16_t)slot))
            return ctr_unsupported(k, "DSP1 command 2 busy");
        uint16_t previous = *cursor_word;
        for (unsigned i = 0; i < n; ++i) {
            saved[i] = ring[(pos + i) % cap];
            if (write)
                ring[(pos + i) % cap] = buffer[i];
        }
        *cursor_word = next;
        const char *error = NULL;
        for (unsigned i = 0; i < 65536 && (cpu.apbp.to_dsp.full & 4); ++i) {
            error = rl_teak_step(&cpu, image);
            if (error)
                break;
        }
        if (error || (cpu.apbp.to_dsp.full & 4)) {
            if (write)
                for (unsigned i = 0; i < n; ++i)
                    ring[(pos + i) % cap] = saved[i];
            *cursor_word = previous;
            return ctr_unsupported(k, "%s", error ? error : "DSP1 pipe command budget");
        }
        pending = true;
        if (!write && !ctr_write(addr, saved, n)) {
            *cursor_word = previous;
            return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
        }
    }
    if (write)
        return ctr_reply(k, CTR_OK, 1);
    k->cmd[2] = n;
    ctr_reply(k, CTR_OK, k->r.id == 14 ? 1 : 2);
    ctr_reply_static(k, 0, addr, n);
    return 0;
}

static int write_pipe(ctr_call *k)
{
    if (pipes)
        return transfer(k, true);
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
        if (!rl_teak_mailbox_send(&cpu.apbp.to_host, 0, 1))
            return ctr_unsupported(k, "DSP shutdown acknowledgement busy");
    } else {
        return ctr_unsupported(k, "pipe 2 state %u at step %d", state, phase);
    }
    return ctr_reply(k, CTR_OK, 1);
}

static int set_sem(ctr_call *k)
{
    if (ctr_ipc_translate(k->cmd[0]))
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    if (phase == LIFTED && k->r.normal == 1 && k->cmd[1] <= UINT16_MAX) {
        rl_teak_signal(&cpu, (uint16_t)k->cmd[1]);
        const char *error = advance();
        return error ? ctr_unsupported(k, "%s", error) : ctr_reply(k, CTR_OK, 1);
    }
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
    if (ctr_ipc_translate(k->cmd[0]))
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    if (phase == LIFTED && k->r.normal == 1 && k->cmd[1] <= UINT16_MAX) {
        mask = (uint16_t)k->cmd[1];
        return ctr_reply(k, CTR_OK, 1);
    }
    if (k->r.normal != 1 || k->cmd[1] != 0x2000)
        return ctr_unsupported(k, "non-frame semaphore mask");
    mask = 0x2000;
    return ctr_reply(k, CTR_OK, 1);
}

static int read_pipe(ctr_call *k)
{
    if (pipes)
        return transfer(k, false);
    if (k->cmd[1] != 2 || k->cmd[2] != 0 || phase == EMPTY || phase == LIFTED)
        return ctr_unsupported(k, "expected audio address table read on pipe 2");
    if (k->cmd[0] != ctr_ipc_header(k->r.id, k->r.id == 15 ? 2 : 3, 0))
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    unsigned available = phase == TABLE ? sizeof layout - cursor : 0;
    if (k->r.id == 15) {
        k->cmd[2] = available;
        return ctr_reply(k, CTR_OK, 2);
    }
    unsigned n = (uint16_t)k->cmd[3];
    if (n > available) {
        if (k->r.id == 14)
            return ctr_unsupported(k, "DSP blocking audio table read");
        n = 0;
    }
    uint8_t words[sizeof layout];
    for (unsigned i = 0; i < n; ++i) {
        unsigned pos = cursor + i;
        words[i] = (uint8_t)(layout[pos / 2] >> (8 * (pos & 1)));
    }
    k->cmd[2] = n;
    ctr_reply(k, CTR_OK, k->r.id == 14 ? 1 : 2);
    if (!ctr_reply_static_out(k, 0, words, n))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    cursor += n;
    return 0;
}

/** @brief 3dbrew DSP Services and DSP Registers: reply reads consume the
 * update flag, status queries do not. A command latches until a DSP read. */
/** @brief A direct mailbox request can precede the component's next audio
 * write. Run only the linked image and leave pipe notifications to advance. */
static const char *wait_register(unsigned slot, bool sending)
{
    rl_teak_mailbox *box = sending ? &cpu.apbp.to_dsp : &cpu.apbp.to_host;
    for (unsigned i = 0; ((box->full >> slot) & 1) == sending; ++i) {
        if (phase != LIFTED || pipes)
            return "DSP1 mailbox wait outside a direct component";
        if (i == 65536)
            return "DSP1 mailbox instruction budget";
        const char *error = rl_teak_step(&cpu, image);
        if (error)
            return error;
        int16_t pair[2];
        if (rl_teak_audio(&cpu, 0, pair)) {
            error = ctr_dsp_output(pair, 1);
            if (error)
                return error;
        }
    }
    return NULL;
}

static int mailbox(ctr_call *k)
{
    unsigned id = k->r.id, slot = k->cmd[1];
    if (k->cmd[0] != ((id << 16) | (id == 3 ? 128u : 64u)) || slot >= 3)
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    if (id == 1 || id == 3) {
        const char *error = wait_register(slot, id == 3);
        if (error)
            return ctr_unsupported(k, "%s", error);
    }
    rl_teak_mailbox *reply = &cpu.apbp.to_host;
    uint16_t value;
    switch (id) {
    case 1:
        if (!rl_teak_mailbox_recv(reply, slot, &value))
            return ctr_unsupported(k, "DSP1 empty reply register");
        k->cmd[2] = value;
        break;
    case 2: k->cmd[2] = (reply->full >> slot) & 1; break;
    case 3:
        if (phase != LIFTED)
            return ctr_unsupported(k, "DSP1 direct command without lifted component");
        if (!rl_teak_send(&cpu, slot, (uint16_t)k->cmd[2]))
            return ctr_unsupported(k, "DSP1 command register busy");
        return ctr_reply(k, CTR_OK, 1);
    default: k->cmd[2] = !(cpu.apbp.to_dsp.full & (1u << slot)); break;
    }
    return ctr_reply(k, CTR_OK, 2);
}

static int reply_semaphore(ctr_call *k)
{
    rl_teak_mailbox *reply = &cpu.apbp.to_host;
    unsigned id = k->r.id;
    if (id == 8 || id == 11) {
        if (k->cmd[0] != id << 16)
            return ctr_reply(k, CTR_WRONG_ARG, 1);
        k->cmd[2] = id == 8 ? reply->semaphore : reply->signaled;
        return ctr_reply(k, CTR_OK, 2);
    }
    if (k->cmd[0] != ((id << 16) | 64u))
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    if (id == 10)
        reply->mask = (uint16_t)k->cmd[1];
    else
        rl_teak_mailbox_clear(reply, (uint16_t)k->cmd[1]);
    return ctr_reply(k, CTR_OK, 1);
}

const char *ctr_dsp_wait(const ctr_obj *obj)
{
    if (pending && pipes && obj->kind == CTR_K_EVENT) {
        for (unsigned i = 0; i < 8; ++i)
            if (pipe_irq[i] && &pipe_irq[i]->o == obj && !pipe_irq[i]->signaled)
                return advance();
    }
    return NULL;
}

bool ctr_dsp_doorbell(const ctr_event *e) { return e == semaphore; }

const char *ctr_dsp_signal(void)
{
    if (phase == LIFTED) {
        if (!mask)
            return NULL;
        rl_teak_signal(&cpu, mask);
        return advance();
    }
    if (phase != ACTIVE || !mask || !irq || irq->due)
        return "dsp::DSP frame semaphore outside audio handshake";
    uint32_t bank = 0x1FF50000u + (counter & 1) * 0x20000u;
    if ((uint16_t)ctr_read32(bank) != counter)
        return "dsp::DSP frame counter or bank mismatch";
    const char *error = ctr_dsp_mix(bank - 0x10000, layout + 1);
    if (error)
        return error;
    counter = counter == 65535 ? 2 : counter + 1;
    irq->due = ctr_deadline(4888000);
    ctr_timers_kick();
    return NULL;
}

static int convert(ctr_call *k)
{
    if (k->cmd[0] != 0xc0040)
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    if (k->cmd[1] >= 0x20000)
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    k->cmd[2] = 0x1FF40000u + 2 * k->cmd[1];
    return ctr_reply(k, CTR_OK, 2);
}

static int address(ctr_call *k)
{
    if (k->r.normal != 1 || ctr_ipc_translate(k->cmd[0]))
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    uint32_t addr = k->cmd[1];
    bool physical = k->r.id == 0x18;
    uint32_t result = physical ? ctr_gsp_to_phys(addr) : ctr_gsp_to_virt(addr);
    if (!result || !ctr_mem_ok(physical ? addr : result, 1, false))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    k->cmd[2] = result;
    return ctr_reply(k, CTR_OK, 2);
}

/** @brief The virtual console has an empty jack, independent of the host audio device. */
static int headphone_status(ctr_call *k)
{
    if (k->cmd[0] != 0x1f0000)
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    k->cmd[2] = 0;
    return ctr_reply(k, CTR_OK, 2);
}

static int occupied(ctr_call *k)
{
    if (k->cmd[0] != 0x210000)
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    k->cmd[2] = phase != EMPTY;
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
    { 0x0001, "RecvData", mailbox },
    { 0x0002, "RecvDataIsReady", mailbox },
    { 0x0003, "SendData", mailbox },
    { 0x0004, "SendDataIsEmpty", mailbox },
    { 0x0007, "SetSemaphore", set_sem },
    { 0x0008, "GetSemaphore", reply_semaphore },
    { 0x0009, "ClearSemaphore", reply_semaphore },
    { 0x000A, "MaskSemaphore", reply_semaphore },
    { 0x000B, "CheckSemaphoreRequest", reply_semaphore },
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
    { 0x0018, "GetPhysicalAddress", address },
    { 0x0019, "GetVirtualAddress", address },
    { 0x001F, "GetHeadphoneStatus", headphone_status },
    { 0x0021, "GetIsDspOccupied", occupied },
};
/// coverage:end

CTR_SERVICE_TABLE(dsp, dsp_cmds)

/// coverage: 3ds/ipc dsp::DSP:*
const ctr_service ctr_srv_dsp = { "dsp::DSP", dsp_handle, dsp_name };
