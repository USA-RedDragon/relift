/**
 * @file srv_ir.c
 * @brief 3dbrew IR Services and IRU command pages. A disconnected IrDA
 * port has no incoming light. Sends drain at the selected UART divisor,
 * assuming one start and one stop bit, sampled at display boundaries.
 */
#include "ctrsvc.h"
#include "services.h"
#include "srv_hid.h"
#include <string.h>

enum { READY = 1, SEND, RECEIVE };

static struct {
    unsigned sessions;
    ctr_session *owner;
    ctr_event *sent, *received;
    ctr_memblock *rx;
    uint64_t deadline;
    uint8_t rate;
    bool automatic;
    ctr_ir_lines lines;
} ir;

const ctr_ir_lines *ctr_ir_state(void)
{
    return &ir.lines;
}

static void sleep_mode(bool enabled)
{
    ir.lines.io_state = enabled;
    ir.lines.ier = enabled ? 16 : 0;
}

static void transfer(bool active)
{
    if (ir.automatic)
        sleep_mode(!active);
}

typedef struct extra_pad {
    ctr_session *owner;
    ctr_memblock *block;
    ctr_event *event;
    uint64_t period, next, last;
    uint32_t index, held;
    uint8_t ring[0x98];
} extra_pad;

static extra_pad pad;

typedef struct irnop {
    ctr_session *owner;
    ctr_memblock *block;
    ctr_event *events[3];
    bool shared;
    uint32_t rx_size;
    uint8_t local[0x30];
} irnop;

static irnop user;

static void release_user(void)
{
    for (unsigned i = 0; i < 3; i++)
        if (user.events[i])
            ctr_obj_unref(&user.events[i]->o);
    if (user.block)
        ctr_obj_unref(&user.block->o);
    user = (irnop){0};
}

static void release_pad(void)
{
    if (pad.block)
        ctr_obj_unref(&pad.block->o);
    if (pad.event)
        ctr_obj_unref(&pad.event->o);
    pad = (extra_pad){0};
}

static void cancel_receive(void)
{
    if (ir.rx)
        ctr_obj_unref(&ir.rx->o);
    ir.rx = NULL;
}

static void shutdown_port(void)
{
    cancel_receive();
    ir.deadline = 0;
    ir.owner = NULL;
    ir.lines = (ctr_ir_lines){0};
    if (ir.sent)
        ctr_obj_unref(&ir.sent->o);
    if (ir.received)
        ctr_obj_unref(&ir.received->o);
    ir.sent = ir.received = NULL;
}

static void drop(ctr_obj *o)
{
    if ((ctr_session *)o == ir.owner)
        shutdown_port();
    if ((ctr_session *)o == pad.owner)
        release_pad();
    if ((ctr_session *)o == user.owner)
        release_user();
    ir.sessions--;
}

bool ctr_ir_attach(ctr_session *s)
{
    if (ir.sessions >= 2)
        return false;
    ir.sessions++;
    s->o.drop = drop;
    return true;
}

static void word(uint8_t *p, uint32_t n)
{
    n = rl_guest_order32(n);
    memcpy(p, &n, 4);
}

static void sample_pad(uint64_t now)
{
    if (!pad.period || now < pad.next)
        return;
    pad.next = now + pad.period - (now - pad.next) % pad.period;
    ctr_hid_input in = ctr_hid_extra();
    uint32_t keys = in.keys & CTR_KEY_EXTRA;
    uint8_t *e = pad.ring + 0x18 + 16 * pad.index;
    word(e, keys);
    word(e + 4, keys & ~pad.held);
    word(e + 8, pad.held & ~keys);
    word(e + 12, (uint16_t)in.cstick_x | (uint32_t)(uint16_t)in.cstick_y << 16);
    pad.held = keys;
    if (!pad.index) {
        word(pad.ring + 8, (uint32_t)pad.last);
        word(pad.ring + 12, (uint32_t)(pad.last >> 32));
        word(pad.ring, (uint32_t)now);
        word(pad.ring + 4, (uint32_t)(now >> 32));
        pad.last = now;
    }
    word(pad.ring + 16, pad.index);
    pad.index = (pad.index + 1) % 8;
    if (pad.block->private_map && pad.block->mapped)
        rl_vm_kernel_write(&ctr_p.vm, pad.block->mapped, pad.ring, sizeof pad.ring);
    else
        memcpy(pad.block->shm.host, pad.ring, sizeof pad.ring);
    ctr_event_signal(pad.event);
}

void ctr_ir_tick(uint64_t now)
{
    if (ctr_p.exiting)
        return;
    sample_pad(now);
    if (ir.deadline && now >= ir.deadline) {
        ir.deadline = 0;
        transfer(false);
        ctr_event_signal(ir.sent);
    }
}

static int send_data(ctr_call *k)
{
    static const unsigned divisor[] = {10, 12, 16, 24, 32, 48, 64, 96, 120, 192, 384, 20, 30, 60, 160, 240};
    uint32_t size = k->cmd[1], addr, len;
    uint8_t bytes[0x800];
    uint32_t result = CTR_OK;
    if (!size || size > sizeof bytes)
        result = 0xe0e10fec;
    else if (ir.deadline || ir.rx)
        result = 0xe0210cca;
    else if (!ctr_in_mapped(k, 0, &addr, &len) || len != size || k->r.mapped[0].perm != CTR_PERM_R ||
             !ctr_read(addr, bytes, size))
        result = CTR_INVALID_ADDRESS;
    else {
        transfer(true);
        ir.deadline = ctr_ticks() + (CTR_TICK_HZ * size * 10 * divisor[ir.rate - 3] + 1151999) / 1152000;
    }
    ctr_reply(k, result, 1);
    ctr_reply_mapped(k, 0);
    return 0;
}

static int receive_data(ctr_call *k)
{
    uint32_t size = k->cmd[1], count = k->cmd[2];
    if (ir.rx || ir.deadline)
        return ctr_reply(k, 0xe0210cca, 1);
    if (!count || count > size)
        return ctr_reply(k, 0xe0e10fec, 1);
    if (k->cmd[4] || k->r.handle_count != 1 || k->r.handles[0]->kind != CTR_K_MEMBLOCK)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    ctr_memblock *b = (ctr_memblock *)k->r.handles[0];
    if (size > b->size || !(b->other_perm & CTR_PERM_W))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    if ((uint8_t)k->cmd[3])
        return ctr_unsupported(k, "variable receive timeout");
    ctr_obj_ref(&b->o);
    ir.rx = b;
    transfer(true);
    return ctr_reply(k, CTR_OK, 1);
}

static int copy_handles(ctr_call *k, ctr_obj *first, ctr_obj *second)
{
    uint32_t h, other = 0;
    uint32_t result = ctr_handle_add(first, &h);
    if (result != CTR_OK)
        return ctr_reply(k, result, 1);
    if (second) {
        result = ctr_handle_add(second, &other);
        if (result != CTR_OK) {
            ctr_handle_close(h);
            return ctr_reply(k, result, 1);
        }
    }
    k->cmd[0] = ctr_ipc_header(k->r.id, 1, second ? 3 : 2);
    k->cmd[1] = CTR_OK;
    k->cmd[2] = second ? 0x4000000 : 0;
    k->cmd[3] = h;
    if (second)
        k->cmd[4] = other;
    return 0;
}

static int command(ctr_call *k)
{
    unsigned id = k->r.id;
    bool setter = id == 9 || id == 11 || id == 17 || id == 18;
    unsigned args = id == 3 ? 0x42 : id == 5 ? 0xc2 : setter ? 0x40 : 0;
    if (k->cmd[0] != ((id << 16) | args))
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    if (id == 1) {
        if (user.owner || (ir.owner && ir.owner != k->s))
            return ctr_reply(k, CTR_LIMIT, 1);
        shutdown_port();
        ir.sent = ctr_event_new(CTR_RESET_ONESHOT);
        if (!ir.sent)
            return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
        ir.owner = k->s;
        ir.rate = 6;
        ir.automatic = true;
        return ctr_reply(k, CTR_OK, 1);
    }
    if (ir.owner != k->s)
        return ctr_reply(k, CTR_INVALID_COMBINATION, 1);
    uint32_t value = 0;
    switch (id) {
    case 2: shutdown_port(); return ctr_reply(k, CTR_OK, 1);
    case 3: return send_data(k);
    case 4:
        if (ir.rx)
            return ctr_unsupported(k, "waiting for send while receiving");
        if (ir.deadline)
            transfer(false);
        ir.deadline = 0;
        return ctr_reply(k, CTR_OK, 1);
    case 5: return receive_data(k);
    case 6:
        if (ir.deadline)
            return ctr_unsupported(k, "waiting for receive while sending");
        if (ir.rx)
            transfer(false);
        cancel_receive();
        break;
    case 7:
        if (!ir.rx)
            return ctr_reply(k, 0xc8810fef, 1);
        break;
    case 8: value = !ir.deadline; break;
    case 9: {
        uint8_t rate = (uint8_t)k->cmd[1];
        if (rate < 3 || rate > 18)
            return ctr_reply(k, 0xe0e10fed, 1);
        ir.rate = rate;
        return ctr_reply(k, CTR_OK, 1);
    }
    case 10: value = ir.rate; break;
    case 11:
    case 17:
    case 18:
        value = id == 17 ? (uint8_t)k->cmd[1] : k->cmd[1];
        if (value > 1)
            return ctr_reply(k, CTR_INVALID_ENUM, 1);
        if (id == 11)
            ir.lines.gpio = value ? 0x10 : 0;
        else if (id == 17)
            ir.automatic = value != 0;
        else
            sleep_mode(value != 0);
        return ctr_reply(k, CTR_OK, 1);
    case 12: value = (ir.lines.gpio >> 5) & 1; break;
    case 16: break;
    case 13:
    case 14: {
        ctr_event **event = id == 13 ? &ir.sent : &ir.received;
        if (!*event)
            *event = ctr_event_new(CTR_RESET_ONESHOT);
        if (!*event)
            return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
        return copy_handles(k, &(*event)->o, NULL);
    }
    case 15: value = ir.deadline ? SEND : ir.rx ? RECEIVE : READY; break;
    default: return ctr_reply(k, CTR_WRONG_ARG, 1);
    }
    k->cmd[2] = value;
    return ctr_reply(k, CTR_OK, 2);
}

/// coverage:region 3ds/ipc kind=entries prefix=ir:u:
static const ctr_cmd commands[] = {
    { 0x0001, "Initialize", command },
    { 0x0002, "Shutdown", command },
    { 0x0003, "StartSendTransfer", command },
    { 0x0004, "WaitSendTransfer", command },
    { 0x0005, "StartRecvTransfer", command },
    { 0x0006, "WaitRecvTransfer", command },
    { 0x0007, "GetRecvTransferCount", command },
    { 0x0008, "GetSendState", command },
    { 0x0009, "SetBitRate", command },
    { 0x000A, "GetBitRate", command },
    { 0x000B, "SetIRLEDState", command },
    { 0x000C, "GetIRLEDRecvState", command },
    { 0x000D, "GetSendFinishedEvent", command },
    { 0x000E, "GetRecvFinishedEvent", command },
    { 0x000F, "GetTransferState", command },
    { 0x0010, "GetErrorStatus", command },
    { 0x0011, "SetSleepModeActive", command },
    { 0x0012, "SetSleepModeState", command },
};
/// coverage:end

CTR_SERVICE_TABLE(iru, commands)

/// coverage: 3ds/ipc ir:u:*
const ctr_service ctr_srv_iru = { "ir:u", iru_handle, iru_name };

static int extra(ctr_call *k)
{
    uint32_t id = k->r.id;
    if (k->cmd[0] != ((id << 16) | (id == 2 ? 0x80u : 0)))
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    if (pad.owner && pad.owner != k->s)
        return ctr_reply(k, CTR_LIMIT, 1);
    if (id == 3) {
        pad.period = 0;
        return ctr_reply(k, CTR_OK, 1);
    }
    if (id == 2) {
        if (user.owner)
            return ctr_reply(k, CTR_LIMIT, 1);
        if (k->cmd[1] < 10 || k->cmd[1] > 21)
            return ctr_reply(k, CTR_WRONG_ARG, 1);
        if ((uint8_t)k->cmd[2])
            return ctr_unsupported(k, "uncalibrated C-stick input");
    }
    if (!pad.owner) {
        pad.block = ctr_memblock_kernel(CTR_PAGE, CTR_PERM_R | CTR_PERM_W, CTR_PERM_R);
        pad.event = ctr_event_new(CTR_RESET_ONESHOT);
        if (!pad.block || !pad.event) {
            release_pad();
            return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
        }
        pad.owner = k->s;
    }
    if (id == 1)
        return copy_handles(k, &pad.block->o, &pad.event->o);
    pad.period = (k->cmd[1] * CTR_TICK_HZ + 999) / 1000;
    pad.next = ctr_ticks() + pad.period;
    return ctr_reply(k, CTR_OK, 1);
}

/// coverage:region 3ds/ipc kind=entries prefix=ir:rst:
static const ctr_cmd extra_commands[] = {
    { 0x0001, "GetHandles", extra },
    { 0x0002, "Initialize", extra },
    { 0x0003, "Shutdown", extra },
};
/// coverage:end

CTR_SERVICE_TABLE(irrst, extra_commands)

/// coverage: 3ds/ipc ir:rst:*
const ctr_service ctr_srv_irrst = { "ir:rst", irrst_handle, irrst_name };

/** @brief 3dbrew IRUSER Shared Memory: status and buffer-info records are
 * local for InitializeIrnop and interleaved with packet arrays for Shared. */
static uint8_t *metadata(void)
{
    if (!user.shared)
        return user.local;
    ctr_memblock *b = user.block;
    ctr_memblock *owner = b->has_shm ? b : b->backing;
    if (!owner || !owner->has_shm || owner->private_map)
        return NULL;
    return (uint8_t *)owner->shm.host + b->backing_offset;
}

static int init_user(ctr_call *k)
{
    uint32_t *p = k->cmd;
    bool shared = k->r.id == 0x18;
    if (p[0] != (shared ? 0x180182u : 0x10182u) || p[7] || k->r.handle_count != 1 ||
        k->r.handles[0]->kind != CTR_K_MEMBLOCK)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (user.owner || ir.owner || pad.period)
        return ctr_reply(k, CTR_LIMIT, 1);
    ctr_memblock *block = (ctr_memblock *)k->r.handles[0];
    if (!p[1] || p[1] > block->size || (uint64_t)p[2] + p[4] + (shared ? 0x30 : 0) > p[1] ||
        p[3] > p[2] / 8 || p[5] > p[4] / 8)
        return ctr_reply(k, CTR_INVALID_SIZE, 1);
    if (!(block->other_perm & CTR_PERM_W) || (!block->has_shm && !block->backing))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    if (p[6] < 3 || p[6] > 18)
        return ctr_reply(k, CTR_INVALID_ENUM, 1);
    user.owner = k->s;
    user.block = block;
    ctr_obj_ref(&block->o);
    user.shared = shared;
    user.rx_size = shared ? p[2] : 0;
    uint8_t *header = metadata();
    if (!header) {
        release_user();
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    }
    memset(header, 0, 0x20);
    header[14] = 1;
    memset(header + 0x20 + user.rx_size, 0, 0x10);
    return ctr_reply(k, CTR_OK, 1);
}

static int user_command(ctr_call *k)
{
    uint32_t id = k->r.id;
    if (k->cmd[0] != ((id << 16) | (id == 0x1a ? 0x40u : 0)))
        return ctr_reply(k, CTR_WRONG_ARG, 1);
    if (user.owner != k->s)
        return ctr_reply(k, CTR_INVALID_COMBINATION, 1);
    if (id == 2) {
        release_user();
        return ctr_reply(k, CTR_OK, 1);
    }
    if (id >= 10 && id <= 12) {
        ctr_event **e = &user.events[id - 10];
        if (!*e)
            *e = ctr_event_new(CTR_RESET_ONESHOT);
        if (!*e)
            return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
        return copy_handles(k, &(*e)->o, NULL);
    }
    uint8_t *header = metadata();
    if (!header)
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    if (id == 0x1a)
        header[11] = (uint8_t)k->cmd[1];
    else
        memset(header + (id == 3 ? 0x10 : 0x20 + user.rx_size), 0, 12);
    return ctr_reply(k, CTR_OK, 1);
}

/// coverage:region 3ds/ipc kind=entries prefix=ir:USER:
static const ctr_cmd user_commands[] = {
    { 0x0001, "InitializeIrnop", init_user },
    { 0x0002, "FinalizeIrnop", user_command },
    { 0x0003, "ClearReceiveBuffer", user_command },
    { 0x0004, "ClearSendBuffer", user_command },
    { 0x000A, "GetReceiveEvent", user_command },
    { 0x000B, "GetSendEvent", user_command },
    { 0x000C, "GetConnectionStatusEvent", user_command },
    { 0x0018, "InitializeIrnopShared", init_user },
    { 0x001A, "SetOwnMachineId", user_command },
};
/// coverage:end

CTR_SERVICE_TABLE(iruser, user_commands)

/// coverage: 3ds/ipc ir:USER:*
const ctr_service ctr_srv_iruser = { "ir:USER", iruser_handle, iruser_name };
